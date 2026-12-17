#lang rosette
;; Exercise seal reuse, incorrect wiring, and the concrete fill/drain trace.
;; SPDX-License-Identifier: Apache-2.0
(require rackunit racket/match
         "composition-checks.rkt"
         (only-in "../../../rspecl/proof.rkt" prove-transaction transaction-for?)
         (only-in "../../../rspecl/runner.rkt" prove-design child_definition)
         (only-in "queue-mutants.rhdl" front back pair_series wrong_ready_series broken_ready broken_payload
                  tapped_mask qualified_ready mixed wrong_lane undersized buffered crossed bypassed leaky
                  arbiter_definition fifo_definition)
         "queue-negatives.rspl"
         (only-in "../queue-pair-series.rspl" QueuePairSeries)
         (only-in "../shift-queue.rspl" ShiftQueue)
         (only-in "../arbiter-queue.rspl" ArbiterQueue)
         (only-in "../arbiter.rspl" arbitrated_transfers)
         (only-in "../buffered-arbiter-queue.rspl" BufferedArbiterQueue)
         (only-in "../../../rhodium/formal/refinement.rkt" pack-pins unpack-pins)
         (only-in "../../../rspecl/tests/exchange-replay.rkt" checked-stepper verdicts rtl-trace)
         "../../../rhodium/formal/engine.rkt")

(module+ test
  (define small (prove-design front QueuePair))
  (define large (prove-design back QueuePair))
  (define series-seals (hash "front" small "back" large))
  (test-case "the observer must establish each obligation using the right public seal"
    (for ([fault '("initial" "step" "claim" "cover")]
          [failure '(#rx"observer-initial/invariant" #rx"observer-step/invariant"
                     #rx"observer-step/token" #rx"observer-cover/can_choose")])
      (check-exn failure (lambda () (prove-design front (faulty_observer fault) #:from small)))))

  (test-case "a transfer-preserving ready change differs from a broken handoff"
    (define leaf (prove-design (child_definition back "a") ShiftQueue))
    (define children (hash "a" leaf "b" leaf))
    (define public (QueuePair back #:transaction_view #t))
    (define direct (checked_handoff back))
    (define (prove top view) (prove-transaction top view children))
    (check-true (transaction-for? (prove qualified_ready public) qualified_ready public))
    (check-true (transaction-for? (prove back direct) back direct))
    (check-exn #rx"direct_ready not proved" (lambda () (prove qualified_ready direct)))
    (check-exn #rx"diagnostic not proved" (lambda () (prove back (checked_handoff back #:claim_mask #t))))
    (check-exn #rx"step/space-for-accept" (lambda () (prove broken_ready public)))
    (check-exn #rx"step/successor" (lambda () (prove broken_payload public)))
    (check-exn #rx"unknown or reversed wire" (lambda () (prove tapped_mask public))))

  (test-case "wrong capacity, swapped seals, reversed history and a broken series handoff"
    (define (attempt top spec [children series-seals])
      (lambda () (prove-design top spec #:children children)))
    (check-exn #rx"shared child contract requires supplied evidence" (lambda () (prove-design pair_series QueuePairSeries)))
    (check-exn #rx"expected occurrences" (attempt pair_series QueuePairSeries (hash "front" small)))
    (check-exn #rx"actual RTL occurrence" (attempt pair_series QueuePairSeries (hash "front" large "back" small)))
    (check-exn #rx"exact public contract" (attempt pair_series wrong_capacity_series))
    (check-exn #rx"step/(allowed|retire-oldest|successor)" (attempt pair_series reversed_series))
    (check-exn #rx"step/space-for-accept" (attempt wrong_ready_series (mutant-plan QueuePairSeries pair_series))))

  (test-case "from reset the RTL refuses the second offer, then fills and drains six words"
    (define rows
      (append (list (sample #t #f 0 #f))
              (for/list ([i (in-range 1 18)]) (sample #f #t (modulo i 4) #f))
              (make-list 16 (sample #f #f 0 #t))))
    (define trace (rtl-trace pair_series rows))
    (for ([edge trace]) (check-equal? (second edge) '()))
    (define pins (map first trace))
    (check-true (hash-ref (second pins) "ingress.ready"))
    (check-false (hash-ref (third pins) "ingress.ready")) ; one pending, five free
    ;; Count handshakes independently of the monitor's sampler.
    (define accepted
      (for/list ([p pins] #:when (and (hash-ref p "ingress.valid") (hash-ref p "ingress.ready")))
        (hash-ref p "ingress.bits")))
    (define retired
      (for/list ([p pins] #:when (and (hash-ref p "egress.valid") (hash-ref p "egress.ready")))
        (hash-ref p "egress.bits")))
    (check-equal? (length accepted) 6)
    (check-equal? retired accepted)
    (define monitor (QueuePairSeries pair_series #:transaction_view #t))
    (for ([v (verdicts monitor trace)]) (check-true (hash-ref v "allowed"))))

  (test-case "an undersized FIFO refuses the second offer; crossing payloads retires the loser"
    (define (row rst a b ready)
      (hash "reset" rst "ingress[0].valid" (number? a) "ingress[0].bits" (or a 0)
            "ingress[1].valid" (number? b) "ingress[1].bits" (or b 0) "egress.ready" ready))
    (define inputs (list (row #t #f #f #f) (row #f 1 2 #f) (row #f 3 #f #f) (row #f #f #f #t)))
    (for ([top (list mixed undersized wrong_lane)] [room? '(#t #f #t)] [word '(1 1 2)])
      (define pins (map (checked-stepper top) inputs))
      (check-true (hash-ref (second pins) "ingress[0].ready"))
      (check-equal? (hash-ref (third pins) "ingress[0].ready") room?)
      (check-true (hash-ref (last pins) "egress.valid"))
      (check-equal? (hash-ref (last pins) "egress.bits") word)))

  (test-case "the losing lane and unchecked payload cannot justify the queue history"
    (define view (ArbiterQueue mixed #:transaction_view #t))
    (define children (hash "arbiter_stage" (prove-design arbiter_definition arbitrated_transfers)
                           "shift_queue_stage" (prove-design fifo_definition ShiftQueue)))
    (check-exn #rx"step/successor" (lambda () (prove-transaction wrong_lane view children)))
    (check-exn #rx"relation type mismatch: q" (lambda () (prove-transaction undersized view children)))
    (for ([fault '("word-unconstrained" "payload" "ready")]
          [goal '(#rx"step/successor" #rx"step/successor" #rx"step/@domain/exclusive-ingress")])
      (check-exn goal (lambda () (prove-design mixed (candidate fault))))))

  (test-case "buffer and gate must preserve transfers at their actual pins"
    (define plan (mutant-plan BufferedArbiterQueue buffered))
    (check-exn #rx"step/successor" (lambda () (prove-design crossed plan)))
    (check-exn #rx"step/space-for-accept" (lambda () (prove-design bypassed plan)))
    (check-exn #rx"forward/@domain/exclusive-ingress" (lambda () (prove-design leaky LeakyGate)))))

;; Standalone ShiftQueue RTL and cycle-model replay.

(define occ (string-append fifo_root ".occupied"))
(define payload (string-append fifo_root ".payload"))
(define plan (prepare_transition_snapshot snapshot "clock"))
(define faulty (prepare_transition_snapshot faulty_snapshot "clock"))

;; Slot zero is the least-significant packed element and the oldest item.
;; Mask 10 is a hole, not a queue of length one. Inactive payloads are irrelevant.
(define (contents state)
  (define n (case (bitvector->natural (hash-ref state occ))
              [(0) 0] [(1) 1] [(3) 2] [else (error 'contents "noncompact occupied slots")]))
  (define bits (bitvector->natural (hash-ref state payload)))
  (for/list ([i (in-range n)]) (bitwise-bit-field bits (* 2 i) (* 2 (add1 i)))))

(define (sample reset offer data consume)
  (hash "reset" reset "ingress.valid" offer "ingress.bits" data "egress.ready" consume))

(define (pins s) (pack-pins in_layout s))
(define (rename-state state from to)
  (for/hash ([suffix '(".occupied" ".payload")])
    (values (string-append to suffix) (hash-ref state (string-append from suffix)))))
(define (fault-state state) (rename-state state fifo_root bad_root))

;; Derive presence and events solely from RTL ports, never from the spec's care bits.
(define (rtl-view ports s)
  (define (port k) (bitvector->natural (hash-ref ports k)))
  (define ready (= 1 (port "ingress.ready")))
  (define valid (= 1 (port "egress.valid")))
  (define cycle (hash "ingress.ready" ready "egress.valid" valid))
  (define en (if (and ready (hash-ref s "ingress.valid")) (hash "accepted" (hash-ref s "ingress.bits")) (hash)))
  (if (hash-ref s "reset")
      (values (hash) (hash "reset" #t))
      (values (if valid (hash-set cycle "egress.bits" (port "egress.bits")) cycle)
              (if (and valid (hash-ref s "egress.ready")) (hash-set en "retired" (port "egress.bits")) en))))

;; Zero-based edge index; retain the startup bits and entire input prefix for replay.
(struct mismatch (start prefix edge field expected actual) #:transparent)
(define (replay p start trace)
  (unless (and (pair? trace) (hash-ref (car trace) "reset")) (error 'replay "expected initial reset edge"))
  (let/ec stop
    (for/fold ([rtl start] [q '()] #:result 'matched)
              ([s trace] [index (in-naturals)])
      (define (compare field expected actual)
        (unless (equal? expected actual)
          (stop (mismatch start (take trace (add1 index)) index field expected actual))))
      (define edge (step_transition p (if (eq? p faulty) (fault-state rtl) rtl) (pins s)))
      (for ([o (transition_step_obligations edge)])
        (compare (hash-ref o "diagnostic") #t (hash-ref o "condition")))
      (define outputs (transition_step_outputs edge))
      (define-values (cycle events) (rtl-view (unpack-pins out_layout outputs) s))
      (match-define (list want-cycle want-events next-q) (spec_row q s))
      ;; Compare field names and values, not the host hash table's equality mode.
      (compare 'outputs (for/hash ([(k v) want-cycle]) (values k v)) cycle)
      (compare 'events (for/hash ([(k v) want-events]) (values k v)) events)
      ;; Additional binding diagnostics, not extra outputs in the abstract cycle contract.
      (unless (hash-ref s "reset")
        (compare 'count (length q) (bitvector->natural (hash-ref outputs "count")))
        (compare 'mask (sub1 (arithmetic-shift 1 (length q))) (bitvector->natural (hash-ref outputs "mask"))))
      (define after (if (eq? p faulty) (rename-state (transition_step_state edge) bad_root fifo_root) (transition_step_state edge)))
      (compare 'occupied-prefix (sub1 (arithmetic-shift 1 (length next-q))) (bitvector->natural (hash-ref after occ)))
      (compare 'contents next-q (contents after))
      (values after next-q))))

(define reset (sample #t #t 3 #t))
(define start (hash occ 2 payload 15))
(module+ test
  ;; Start even from malformed masks; do not assume compactness or cleared data before reset.
  (for* ([mask (in-range 4)] [bits (in-range 16)])
    (check-equal? (replay plan (hash occ mask payload bits) (list reset)) 'matched))

  ;; Reach each abstract queue by genuine enqueue edges; never inject its desired state.
  (define words (range 4))
  (define queues (append '(()) (map list words) (for*/list ([a words] [b words]) (list a b))))
  (define cases 0)
  (for* ([q queues] [rst '(#f #t)] [offer '(#f #t)] [consume '(#f #t)] [word words])
    (define prefix (cons reset (map (lambda (x) (sample #f #t x #f)) q)))
    (check-equal? (replay plan start (append prefix (list (sample rst offer word consume)))) 'matched)
    (set! cases (add1 cases)))
  (check-equal? cases 672)

  ;; A deliberately unreachable hole violates the real assertion when active, not on reset.
  (for ([rst '(#f #t)])
    (define edge (step_transition plan start (pins (sample rst #f 0 #f))))
    (match-define (list o) (transition_step_obligations edge))
    (check-equal? (hash-ref o "label") "shift_queue_valids_are_compact")
    (check-equal? (hash-ref (hash-ref o "diagnostic") "module_path") fifo_root)
    (check-equal? (transition_step_validity edge) rst))

  ;; Fault in executable RTL, not in the observer. A stalled valid offer is already observable.
  (define bad-trace (list reset (sample #f #t 2 #f) (sample #f #f 0 #f)))
  (define failure (replay faulty start bad-trace))
  (check-true (mismatch? failure))
  (check-equal? (mismatch-edge failure) 2)
  (check-equal? (mismatch-field failure) 'outputs)
  (check-equal? (hash-ref (mismatch-expected failure) "egress.bits") 2)
  (check-equal? (hash-ref (mismatch-actual failure) "egress.bits") 0)
  (check-equal? (replay faulty (mismatch-start failure) (mismatch-prefix failure)) failure)
  (check-equal? (replay plan start bad-trace) 'matched)

  ;; No register or user output is needed to keep a guarded verification effect alive.
  (define guarded (prepare_transition_snapshot guarded_snapshot "clock"))
  (for* ([rst '(0 1)] [g '(0 1)] [c '(0 1)])
    (define edge (step_transition guarded (hash) (hash "reset" rst "enabled" g "condition" c)))
    (check-equal? (transition_step_validity edge) (or (= rst 1) (= g 0) (= c 1)))))

(module+ test
  (define queue-leaf fifo_definition)
  (match-define (list "leaf" prefix cycle leaf-view projection hints) (ShiftQueue queue-leaf #:proof_plan #t))
  (define (leaf-candidate weakened mapping [physical (second hints)])
    (lambda (_ #:proof_plan _query) (list "leaf" prefix weakened leaf-view mapping (list (first hints) physical))))
  (test-case "a don't-care payload cannot justify the FIFO guarantee"
    ;; Mask the actual and expected pins alike. Only the retired event still cares about the data.
    (define no-head (hash-update (second hints) "outputs"
                                (lambda (pins) (hash-set pins "egress.bits" (hash-ref (hash-ref ignored_head "outputs") "egress.bits")))))
    (check-exn #rx"cycle-view-step/(allowed|retire-oldest) not proved"
               (lambda () (prove-design queue-leaf (leaf-candidate (without_head_promise cycle) projection no-head)))))
  (test-case "an unrelated mask is not the cycle queue history"
    (check-exn #rx"missing or mistyped cycle state: mask"
               (lambda () (prove-design queue-leaf (leaf-candidate cycle (hash "q" "mask")))))))
