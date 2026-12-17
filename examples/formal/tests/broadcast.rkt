#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit (only-in "../../../rspecl/tests/exchange-replay.rkt" monitor-log)
         racket/match
         "composition-checks.rkt"
         "../../../rspecl/tests/stall-replay.rhm"
         "broadcast-mutants.rhdl"
         (only-in "../broadcast.rspl" Broadcast)
         (only-in "../queued-fork.rspl" QueuedFork)
         (only-in "../atomic-fork.rspl" AtomicFork)
         (only-in "../../../rspecl/runner.rkt" prove-design child_definition)
         (only-in "../../../rspecl/proof.rkt" event-value transaction-step transaction-for?)
         (only-in "../../../rspecl/rtl-boundary.rhm" transaction_parts interface_prefixes
                  event_projection_model)
         (only-in "../../../rhodium/formal/spec.rhm" spec_snapshot)
         (only-in "../../../rhodium/formal/spec-engine.rkt" spec-initial-state)
         (only-in "../../../rhodium/formal/snapshot.rhm" formal_snapshot)
         (only-in "../../../rhodium/formal/engine.rkt" interpret_snapshot)
         (only-in "../../../rhodium/formal/wiring.rhm" leaf_layout)
         (only-in "../../../rhodium/formal/refinement.rkt" pack-pins unpack-pins)
         "weak-broadcast.rspl"
         "../../../rspecl/tests/delivery-trace.rspl"
         (only-in "../broadcast-receipt.rspl" BroadcastReceipt))

(module+ test

  (test-case "clearing both pending bits on a single retirement fails preservation"
    (check-exn #rx"preservation/successor not proved"
               (lambda () (prove-design bad_top (mutant-plan Broadcast good_top #:root bad_root)))))

  ;; Read the uncut RTL's actual output pins before each tick. Only those public samples
  ;; drive the monitor; a matching transaction history need not have matching input-ready cycles.
  (define (row-pins row)
    (match-define (list* rst offered data ready) row)
    (for/fold ([pins (hash "reset" rst "ingress.valid" offered "ingress.bits" data)])
              ([r ready] [i (in-naturals)])
      (hash-set pins (string->immutable-string (format "egress[~a].ready" i)) r)))
  (define (replay top public rows)
    (monitor-log top public (map row-pins rows)))

  (define (success events) (list events '()))
  (define (check-replay top public trace expected)
    ;; Drive rspecsim only from inputs, independently of the pin samples obtained from RTL.
    (define model (Broadcast top))
    (for/fold ([state #f]) ([row trace] [events expected])
      (define-values (next observed) (cycle_row model state (row-pins row)))
      (check-equal? (for/hash ([(k v) observed]) (values k v)) events)
      next)
    (check-equal? (replay top public trace) (map success expected)))

  (define view (Broadcast good_top #:transaction_view #t))
  (for ([n '(1 2 3)] [w '(1 2 8)])
    (test-case (format "Broadcast(~a, ~a): reusable contract and same-edge replacement" n w)
      (define top (broadcast_top n w))
      (define v (Broadcast top #:transaction_view #t))
      (define s (prove-design top Broadcast))
      (define-values (_ m _i _o) (transaction_parts v))
      ;; Check the monitor in the opposite direction as well: an arbitrary retirement must
      ;; match the old word, and replacement must wait for the last outstanding copy.
      (define-symbolic* a b first last (bitvector w))
      (define lanes (range n))
      (define words (for/list ([i lanes]) (define-symbolic* word (bitvector w)) word))
      (define (step history take in recipients data)
        (transaction-step s v history
          (for/fold ([batch (hash "accepted" (event-value take in))]) ([i lanes])
            (hash-set batch (format "delivery[~a]" i)
                      (event-value (and (member i recipients) #t) (if (list? data) (list-ref data i) data))))))
      (define empty (spec-initial-state (spec_snapshot m)))
      (define-values (installed full) (step empty #t a '() a))
      (for ([remaining lanes])
        (define peers (remove remaining lanes))
        (define-values (split pending) (step full #f b peers first))
        (define-values (again _) (step pending #f b peers a))
        (define-values (early _lost) (step pending #t b '() a))
        (define-values (replace fresh) (step pending #t b (list remaining) last))
        (define-values (drain drained) (step fresh #f a lanes words))
        (define-values (extra _end) (step drained #f a (list remaining) b))
        (define first-ok (or (null? peers) (bveq first a)))
        (define last-ok (bveq last a))
        (define copies-ok (for/fold ([ok #t]) ([word words]) (&& ok (bveq word b))))
        (discharge 'last-copy #t
          (&& installed (equal? split first-ok)
              (=> split (&& (or (null? peers) (! again)) (! early) (equal? replace last-ok)
                            (=> replace (&& (equal? drain copies-ok) (=> drain (! extra))))))))
        (for ([i lanes])
          (define key (format "owed[~a]" i))
          (discharge 'split-history split
                     (equal? (hash-ref pending key) (hash-ref (if (= i remaining) full empty) key)))))))

  (test-case "replay: stalled right retires A as B arrives; clear-both instead loses A"
    (define prefix '((#t #t 3 #t #t) (#f #t 1 #f #f) (#f #t 2 #f #f)
                     (#f #t 2 #t #f) (#f #t 2 #f #t)))
    (define trace (append prefix '((#f #f 0 #f #f) (#f #f 0 #f #t) (#f #f 0 #t #f))))
    (define expected (list (hash "reset" #t) (hash "accepted" 1) (hash) (hash "delivery[0]" 1)
                           (hash "accepted" 2 "delivery[1]" 1) (hash) (hash "delivery[1]" 2) (hash "delivery[0]" 2)))
    (check-replay good_top view trace expected)
    (define bad (replay bad_top view prefix))
    (check-equal? (drop-right bad 1) (map success (take expected 4)))
    (check-equal? (last bad) (list (hash "accepted" 2) '("space-1")))))

;; Atomic fanout: reject a partial transfer and corruption of the last lane.

(module+ test
  (define fork-view (AtomicFork fork_good_top #:transaction_view #t))
  (test-case "the same leaf proof plan fails on the one-sided RTL output"
    (check-exn #rx"combinational/outputs not proved"
      (lambda () (prove-design fork_bad_top (mutant-plan AtomicFork fork_good_top)))))

  (define (rtl-simulator top)
    (define snapshot (formal_snapshot top))
    (match-define (list ins outs) (leaf_layout top (interface_prefixes top)))
    (lambda (inputs)
      (define raw (interpret_snapshot snapshot
                    (for/hash ([(k v) (pack-pins ins inputs)]) (values k (bitvector->natural v)))))
      (for/fold ([pins inputs]) ([(k v) (unpack-pins outs raw)])
        (hash-set pins k (if (regexp-match? #rx"[.](valid|ready)$" k) (= v 1) v)))))
  (define simulate (rtl-simulator fork_good_top))
  (define simulate-mutant (rtl-simulator fork_bad_top))
  (define (inputs valid word left right)
    (hash "ingress.valid" valid "ingress.bits" word "egress[0].ready" left "egress[1].ready" right))
  (define (rtl-events pins)
    (for/hash ([port '("ingress" "egress[0]" "egress[1]")] [event '("accepted" "delivery[0]" "delivery[1]")]
               #:when (and (hash-ref pins (string-append port ".valid"))
                           (hash-ref pins (string-append port ".ready"))))
      (values event (hash-ref pins (string-append port ".bits")))))
  (define (rspecsim-events input)
    (for/hash ([(k v) (spec_events input)]) (values k v)))

  (for ([n '(1 2 3)] [w '(1 2 8)])
    (test-case (format "AtomicFork(~a outputs, ~a bits): each lane transfers exactly the ingress word" n w)
      (define top (fork_top n w))
      (define v (AtomicFork top #:transaction_view #t))
      (define seal (prove-design top AtomicFork))
      (define-symbolic* take boolean?)
      (define-symbolic* incoming (bitvector w))
      (define-values (batch expected)
        (for/fold ([batch (hash "accepted" (event-value take incoming))] [expected #t]) ([i (in-range n)])
          (define-symbolic* sent boolean?)
          (define-symbolic* word (bitvector w))
          (values (hash-set batch (format "delivery[~a]" i) (event-value sent word))
                  (&& expected (equal? take sent) (=> take (bveq incoming word))))))
      (define-values (allowed _) (transaction-step seal v (hash) batch))
      (discharge 'all-lanes #t (equal? allowed expected))))

  (test-case "only lane 2 corrupts bit 7: handshakes agree, but its payload guarantee fails"
    (define top (fork_top 3 8))
    (check-exn #rx"combinational/outputs not proved"
               (lambda () (prove-design high_bit_top (mutant-plan AtomicFork top))))
    (define pins ((rtl-simulator high_bit_top)
                  (hash "ingress.valid" #t "ingress.bits" #x01
                        "egress[0].ready" #t "egress[1].ready" #t "egress[2].ready" #t)))
    (define v (AtomicFork top #:transaction_view #t))
    (check-equal? (for/hash ([(k x) (sample_events v pins)]) (values k x))
                  (hash "accepted" #x01 "delivery[0]" #x01 "delivery[1]" #x01 "delivery[2]" #x81))
    (define-values (_ verdict) (replay_sample v #f pins))
    (check-equal? (for/hash ([(k x) verdict]) (values k x))
                  (hash "atomic-transfer" #t "payload-0" #t "payload-1" #t
                        "payload-2" #f "allowed" #f)))

  (test-case "all 32 concrete inputs match rspecsim, including transfer of zero"
    (for* ([valid '(#f #t)] [left '(#f #t)] [right '(#f #t)] [word (in-range 4)])
      (define in (inputs valid word left right))
      (define expected (if (and valid left right) (hash "accepted" word "delivery[0]" word "delivery[1]" word) (hash)))
      (check-equal? (rtl-events (simulate in)) expected)
      (check-equal? (rspecsim-events in) expected)))

  (test-case "one-edge replay: left transfers 2, but neither ingress nor right transfers"
    (define in (inputs #t 2 #t #f))
    (define wrong (simulate-mutant in))
    (check-equal? (rtl-events wrong) (hash "delivery[0]" 2))
    (check-equal? (for/hash ([(k v) (sample_events fork-view wrong)]) (values k v)) (hash "delivery[0]" 2))
    (check-equal? (rtl-events (simulate in)) (hash))
    (check-equal? (rspecsim-events in) (hash))
    ;; Replay the *mutant's* pin values through the same executable transaction monitor.
    (define-values (_ verdict) (replay_sample fork-view #f wrong))
    (check-equal? (for/hash ([(k v) verdict]) (values k v))
                  (hash "atomic-transfer" #f "payload-0" #t "payload-1" #t "allowed" #f))))

;; Last delivery across either broadcast implementation.

(module+ test
  (define (child-seal top spec) (prove-design (child_definition top "fanout") spec))
  (define direct-seal (child-seal direct Broadcast))
  (define queued-seal (child-seal queued QueuedFork))
  (define (receipt-view top) (BroadcastReceipt top #:transaction_view #t))
  (test-case "trace safety and terminal feasibility are independent obligations"
    (define seals (hash "fanout" (child-seal single_direct Broadcast)))
    (define subject (child_definition single_direct "fanout"))
    (define seal (hash-ref seals "fanout"))
    (define sealed-only (without-child-proofs (terminal_delivery) subject))
    (prove-design subject (terminal_delivery))
    (check-exn #rx"attempted to reprove a child" (lambda () (prove-design subject sealed-only)))
    (prove-design subject sealed-only #:from seal)
    (check-exn #rx"trace theorem failed: terminal predicate"
               (lambda () (prove-design subject (terminal_delivery #:bad_claim #t) #:from seal)))
    (check-exn #rx"terminal witness is not feasible"
               (lambda () (prove-design subject (terminal_delivery #:bad_witness #t) #:from seal)))
    ;; Same declared Broadcast contract, different specialization of the RTL.
    (check-exn #rx"certified evidence|expected this occurrence"
               (lambda () (prove-design subject sealed-only #:from direct-seal)))
    (prove-design single_direct (delivery_trace) #:children seals)
    (check-exn #rx"trace theorem failed: receipt"
               (lambda () (prove-design single_direct (delivery_trace #:duplicate #t) #:children seals)))
    (check-exn #rx"terminal witness is not feasible"
               (lambda () (prove-design single_direct (delivery_trace #:wrong_word #t) #:children seals)))
    (check-exn #rx"depends on a witnessed symbol"
               (lambda () (prove-design single_direct (delivery_trace #:circular #t) #:children seals)))
    (check-exn #rx"actual RTL occurrence"
               (lambda () (prove-design direct BroadcastReceipt #:children (hash "fanout" queued-seal)))))

  (test-case "same physical fanout and pin-to-batch mapping, but weaker delivery promise"
    (define child (child_definition direct "fanout"))
    (define plan (weak_leaf child #:proof_plan #t))
    (define weak (fourth plan))
    (define strong (Broadcast child #:transaction_view #t))
    (define evidence (prove-design child (fixed-plan plan)))
    (check-true (transaction-for? evidence child weak))
    (check-equal? (spec_snapshot (event_projection_model weak)) (spec_snapshot (event_projection_model strong)))
    (check-exn #rx"exact public contract"
               (lambda () (prove-design direct BroadcastReceipt #:children (hash "fanout" evidence)))))

  (test-case "both-only recorder fails the named last-delivery obligation"
    (define plan (without-child-proofs BroadcastReceipt direct))
    (check-eq? (child_definition direct "fanout") (child_definition receipt_bad_top "fanout"))
    (check-exn #rx"step/last-delivery not proved"
               (lambda () (prove-design receipt_bad_top plan #:children (hash "fanout" direct-seal)))))

  (for* ([q? '(#f #t)] [first-left? '(#t #f)])
    (test-case (format "queued=~a, left-first=~a: split A, simultaneous B, idle" q? first-left?)
      (define top (if q? queued direct))
      (define first (if first-left? "delivery[0]" "delivery[1]"))
      (define last-lane (if first-left? "delivery[1]" "delivery[0]"))
      (define rows (list '(#t #f 0 #t #t) '(#f #t 1 #f #f)
                         (list #f #f 0 first-left? (not first-left?)) '(#f #t 2 #f #f)
                         (list #f #t 2 (not first-left?) first-left?)
                         '(#f #t 2 #f #f) '(#f #f 0 #t #t) '(#f #f 0 #t #t)))
      (define retirement (hash last-lane 1 "pulse" #t))
      (define events (list (hash "reset" #t) (hash "accepted" 1) (hash first 1) (hash)
                           (if q? retirement (hash-set retirement "accepted" 2))
                           (if q? (hash "accepted" 2) (hash)) (hash "delivery[0]" 2 "delivery[1]" 2 "pulse" #t) (hash)))
      (check-equal? (replay top (receipt-view top) rows) (map success events))
      (unless q?
        (define bad (replay receipt_bad_top (receipt-view direct) (take rows 5)))
        (check-equal? (take bad 4) (map success (take events 4)))
        (check-equal? (last bad) (list (hash-remove (list-ref events 4) "pulse") '("last-delivery")))))))
