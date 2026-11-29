#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit racket/match "composition-checks.rkt" "stall-replay.rhm"
         (only-in "arbitrated-broadcast.rkt" replay-distribution)
         "simultaneous-distribution-receipt.rhdl" "weak-broadcast.rspl"
         "../../../examples/formal/distribution-receipt.rspl"
         "../../../examples/formal/prove-distribution-receipt.rhm"
         "../../../examples/formal/arbitrated-broadcast.rspl"
         (only-in "../../../examples/formal/prove-arbitrated-broadcast.rhm" child_seals)
         (only-in "../../../rspecl/runner.rkt" prove-design child_definition)
         (only-in "../../../rspecl/proof.rkt" transaction-for? transaction-step)
         (only-in "../../../rspecl/rtl-boundary.rhm" transaction_batch_model transaction_parts)
         (only-in "../spec.rhm" spec_snapshot) "../spec-engine.rkt")

(define (field k i) (format "~a[~a]" k i))

;; Observe only the receipt seal. Track the ordinal k's payload at acceptance; neither the
;; reference counter nor the expected payload is sourced from recorder registers or the child.
(define (check-ordinals top seal lanes recipients width depth)
  (define view (DistributionReceipt top #:transaction_view #t))
  (check-true (transaction-for? seal top view))
  (define-values (_ m _ins _outs) (transaction_parts view))
  (define model (spec_snapshot m))
  (define old (symbolic-spec-state model))
  (define batch (fresh-fields (hash-ref model "inputs")))
  (define-values (ok next) (transaction-step seal view old batch))
  (define legal (&& ok (spec-state-legal? old)))
  (define rst (hash-ref batch "rst"))
  (define pulse (hash-ref batch "pulse"))
  (define-symbolic* k accepted receipts integer?)
  (define-symbolic* remembered (bitvector width))
  (define delivered (for/list ([i (in-range recipients)]) (define-symbolic* d integer?) d))
  (define pops (for/list ([i (in-range recipients)]) (hash-ref batch (field "pop" i))))
  (define d+ (map (lambda (d pop) (+ d (if pop 1 0))) delivered pops))
  (define-values (takes incoming)
    (for/fold ([count 0] [word (bv 0 width)]) ([i (in-range lanes)])
      (define take (hash-ref batch (field "take" i)))
      (values (+ count (if take 1 0)) (if take (hash-ref batch (field "data" i)) word))))
  (define (holds state a r delivered word)
    (&& (= r (apply min delivered))
        (for/fold ([valid #t]) ([d delivered] [i (in-naturals)])
          (define q (hash-ref state (field "pending" i)))
          (define count (bitvector->natural (sequence-value-count q)))
          (&& valid (<= 0 d a) (= count (- a d)) (<= count (add1 depth))
              (for/fold ([match? #t]) ([v (sequence-value-slots q)] [j (in-naturals)])
                (&& match? (=> (&& (< j count) (= (+ d j) k)) (bveq v word))))))))
  (define base (&& legal rst (>= k 0)))
  (define step (&& legal (! rst) (>= k 0) (holds old accepted receipts delivered remembered)))
  (require-feasible base)
  (require-feasible (&& step pulse (= k receipts) (= takes 1)))
  (when (> recipients 1) (require-feasible (&& step pulse (! (car pops)))))
  (discharge 'reset base (&& (! pulse) (= takes 0) (andmap ! pops)
                             (holds next 0 0 (make-list recipients 0) remembered)))
  (discharge 'one-receipt-per-completion step
             (&& (<= takes 1)
                 (holds next (+ accepted takes) (+ receipts (if pulse 1 0)) d+
                        (if (&& (= takes 1) (= k accepted)) incoming remembered))))
  (discharge 'kth-receipt-word step
             (=> (&& pulse (= k receipts))
                 (&& (< k accepted) (bveq (hash-ref batch "recorded") remembered)))))

(module+ test
  (for* ([policy '(default eager rotating)] [queued? '(#f #t)]
         [shape '((1 1 1 1) (2 2 2 2) (2 3 8 3))])
    (test-case (format "one receipt for the kth all-recipient completion: ~a ~a ~a" policy queued? shape)
      (define-values (top seal) (apply receipt_case (append shape (list policy queued?))))
      (apply check-ordinals top seal shape)))

  (for ([queued? '(#f #t)])
    (define-values (good bad) (receipt_fixtures queued?))
    (define child (child_definition good "distribution"))
    (define seals (child_seals child #f queued?))
    (define cert (prove-design child ArbitratedBroadcast #:children seals))
    (define supplied (hash "distribution" cert))
    (define plan (without-child-proofs DistributionReceipt good))
    (test-case "a supplied child seal suffices; simultaneous-only fails the completion edge"
      (check-eq? child (child_definition bad "distribution"))
      (check-true (transaction-for? (prove-design good plan #:children supplied)
                                    good (DistributionReceipt good #:transaction_view #t)))
      (check-exn #rx"step/receipt-edge not proved" (lambda () (prove-design bad plan #:children supplied))))
    (test-case "receipt pulses include split, replacement, consecutive completions and epoch cancellation"
      (define view (DistributionReceipt good #:transaction_view #t))
      (define (replay top rows) (replay-distribution top view rows #:payload-pins '("receipt_word")))
      (define rows '((#t #f #f #t #t) (#f 1 3 #f #f) (#f #f 2 #f #f)
                     (#f #f #f #t #f) (#f 3 #f #f #t) (#f #f #f #t #t)
                     (#f #f #f #t #t) (#f #f #f #t #t) (#f #f #f #t #t)))
      (define log (replay good rows))
      (check-equal? (map cadr log) (make-list (length rows) '()))
      (define (receipt row) (hash-ref (car row) "receipt" #f))
      (check-equal? (map receipt log) (if queued? '(#f #f #f #f 1 #f 2 #f 3) '(#f #f #f #f 1 2 3 #f #f)))
      (check-equal? (car (list-ref log 3)) (hash "delivery[0]" 1))
      (check-equal? (car (list-ref log 4)) (hash "accepted[0]" 3 "delivery[1]" 1 "receipt" 1))
      (define wrong (replay bad (take rows 5)))
      (check-equal? (take wrong 4) (take log 4))
      (check-equal? (last wrong) (list (hash "accepted[0]" 3 "delivery[1]" 1) '("receipt-edge")))
      ;; Reset before the last recipient takes word 1. Buffered word 2 is also canceled.
      (define epoch (append (take rows 4) '((#t #f #f #t #t) (#f 0 #f #f #f)
                                            (#f #f #f #f #f) (#f #f #f #t #t))))
      (define fresh (replay good epoch))
      (check-equal? (map cadr fresh) (make-list (length epoch) '()))
      (check-equal? (map receipt fresh) '(#f #f #f #f #f #f #f 0)))
    (test-case "identical pins, history and event names do not establish right-recipient accounting"
      (match-define (list "parent" strong bindings req links domain) (ArbitratedBroadcast child #:proof_plan #t))
      (define weak (weaker_view strong "ordered-1"))
      (define weak-cert (prove-design child (lambda (_ #:proof_plan _p)
                                               (list "parent" weak bindings req links domain)) #:children seals))
      (check-true (transaction-for? weak-cert child weak))
      (check-equal? (spec_snapshot (transaction_batch_model weak)) (spec_snapshot (transaction_batch_model strong)))
      (define q (sequence-value (bv 1 2) (list (bv 1 2) (bv 0 2) (bv 0 2))))
      (define old (hash "owed[0]" q "owed[1]" q))
      (define batch (hash "rst" #f "take[0]" #f "data[0]" (bv 0 2) "take[1]" #f "data[1]" (bv 0 2)
                          "pop[0]" #f "out[0]" (bv 0 2) "pop[1]" #t "out[1]" (bv 2 2)))
      (define-values (weak-ok _) (transaction-step weak-cert weak old batch))
      (define-values (strong-ok _next) (transaction-step cert strong old batch))
      (check-true weak-ok)
      (check-false strong-ok)
      (check-exn #rx"exact public contract" (lambda () (prove_receipt good weak-cert))))))
