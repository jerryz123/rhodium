#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit (only-in "../../../rspecl/tests/exchange-replay.rkt" monitor-log)
         racket/match
         "composition-checks.rkt"
         "broadcast-mutants.rhdl"
         (only-in "../../../rspecl/runner.rkt" prove-design child_definition)
         (only-in "../../../rspecl/rtl-boundary.rhm" event_projection_model)
         (only-in "../../../rspecl/proof.rkt" event-value transaction-step)
         "../arbitrated-broadcast.rspl"
         "../arbiter-queue.rspl"
         "../arbiter.rspl"
         "../broadcast.rspl"
         "../queued-fork.rspl"
         "weak-broadcast.rspl"
         "../distribution-receipt.rspl"
         (only-in "../../../rhodium/formal/spec.rhm" spec_snapshot)
         "../../../rhodium/formal/spec-engine.rkt")

(define (child-seals top queued?)
  (hash "queue" (prove-design (child_definition top "queue") queue_order
                              #:implementations (hash '("arbiter_stage") queue_transfers))
        "fanout" (prove-design (child_definition top "fanout") (if queued? QueuedFork Broadcast))))

;; Execute the complete, uncut RTL. Drive the public rspecsim monitor exclusively from
;; observed pre-edge pins, not from RTL internals or a prediction of which lane was ready.
(define (replay-distribution top view rows)
  (monitor-log top view
    (for/list ([row rows])
      (match-define (list rst a b left right) row)
      (hash "reset" rst "ingress[0].valid" (number? a) "ingress[0].bits" (or a 0)
            "ingress[1].valid" (number? b) "ingress[1].bits" (or b 0)
            "egress[0].ready" left "egress[1].ready" right))))

(module+ test
  (for ([queued? '(#f #t)])
    (define-values (good bad crossed dropped) (fixtures queued?))
    (define child (child_definition good "distribution"))
    (define seals (child-seals child queued?))
    (define plan (without-child-proofs ArbitratedBroadcast child))
    (define view (ArbitratedBroadcast child #:transaction_view #t))
    (test-case (format "incorrect handoff breaks suffix equality; dropping a copy violates its space bound, queued=~a" queued?)
      (for ([bad (list crossed dropped)] [goal (list #rx"step/successor not proved" #rx"step/space-1 not proved")])
        (check-exn goal (lambda () (prove-design bad plan #:children seals)))))

    (test-case "crossed and dropped words reach the wrong recipient"
      (define rows '((#t #f #f #f #f) (#f 1 3 #f #f) (#f #f 2 #f #f) (#f #f #f #t #f)))
      (define good-log (replay-distribution child view rows))
      (check-equal? (last good-log) (list (hash "delivery[0]" 1) '()))
      ;; The crossed wire loads current lane 1's word 2 rather than the accepted FIFO head 1.
      (define cross-log (replay-distribution crossed view rows))
      (check-equal? (take cross-log 3) (take good-log 3))
      (check-equal? (last cross-log) (list (hash "delivery[0]" 2) '("ordered-0")))
      ;; Let right resume immediately after missing 1. Broadcast has already replaced it;
      ;; QueuedFork needs a handoff edge first. Both then present 2 as right's *first* word.
      (define resumed (make-list (if queued? 2 1) '(#f #f #f #f #t)))
      (define drop-log (replay-distribution dropped view (append rows resumed)))
      (check-equal? (take drop-log 4) good-log)
      (when queued? (check-equal? (list-ref drop-log 4) (list (hash) '())))
      (check-equal? (last drop-log) (list (hash "delivery[1]" 2) '("ordered-1"))))

    (define cert (prove-design child ArbitratedBroadcast #:children seals))
    (define supplied (hash "distribution" cert))
    (define recorder (without-child-proofs DistributionReceipt good))
    (test-case "a simultaneous-only receipt fails on the final delivery"
      (check-exn #rx"step/receipt-edge not proved" (lambda () (prove-design bad recorder #:children supplied))))
    (test-case "receipt pulses include split, replacement, consecutive completions and epoch cancellation"
      (define view (DistributionReceipt good #:transaction_view #t))
      (define (replay top rows) (replay-distribution top view rows))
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
      (check-equal? (spec_snapshot (event_projection_model weak)) (spec_snapshot (event_projection_model strong)))
      (define q (sequence-value (bv 1 2) (list (bv 1 2) (bv 0 2) (bv 0 2))))
      (define old (hash "owed[0]" q "owed[1]" q))
      (define batch (hash "delivery[1]" (event-value #t (bv 2 2))))
      (define-values (weak-ok _) (transaction-step weak-cert weak old batch))
      (define-values (strong-ok _next) (transaction-step cert strong old batch))
      (check-true weak-ok)
      (check-false strong-ok)
      (check-exn #rx"exact public contract" (lambda () (prove-design good DistributionReceipt #:children (hash "distribution" weak-cert)))))))
