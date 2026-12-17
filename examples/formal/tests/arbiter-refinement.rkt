#lang rosette
;; Independent arbiter pin oracle and reversed-priority counterexample replay.
;; SPDX-License-Identifier: Apache-2.0

(require rackunit racket/match "composition-checks.rkt"
         "../../../rhodium/formal/refinement.rkt"
         "../../../rhodium/formal/engine.rkt"
         "../../../rhodium/formal/spec-engine.rkt"
         (only-in "selector-binding.rhm" interface_prefixes arbiter_definition bad_definition in_layout
                  out_layout correct faulty model arbiter_spec concrete_row grant_view_for)
         (only-in "../../../rspecl/runner.rkt" prove-design)
         (only-in "../../../rspecl/proof.rkt" sample-transaction transaction-step)
         (only-in "../../../rspecl/tests/stall-replay.rhm" sample_events replay_sample)
         (only-in "../arbiter.rspl" Arbiter fixed_transfers))

(define (pins in) (pack-pins in_layout in))
(define (bit v) (bveq v (bv 1 1)))
(define spec (symbolic-spec-edge model))
(define in (edge-inputs spec))
(define bad (combinational_sample faulty (pins in)))

;; Decode the RTL observation independently: care and transfers come from actual pins.
(define (views ports in)
  (define r0 (bit (hash-ref ports "ingress[0].ready")))
  (define r1 (bit (hash-ref ports "ingress[1].ready")))
  (define valid (bit (hash-ref ports "egress.valid")))
  (define data (hash-ref ports "egress.bits"))
  (values (hash "egress.valid" (observation #t valid) "ingress[0].ready" (observation #t r0) "ingress[1].ready" (observation #t r1)
                "egress.bits" (observation valid data) "chosen" (observation valid (hash-ref ports "chosen")))
          (hash "accepted[0]" (observation (&& (hash-ref in "ingress[0].valid") r0) (hash-ref in "ingress[0].bits"))
                "accepted[1]" (observation (&& (hash-ref in "ingress[1].valid") r1) (hash-ref in "ingress[1].bits"))
                "out" (observation (&& valid (hash-ref in "egress.ready")) data))))

(define-values (bad-out bad-events) (views (unpack-pins out_layout (transition_step_outputs bad)) in))
(module+ test
  (test-case "reversed priority still conserves the actual winning transfer"
    ;; Run the shared monitor over the mutant's physical pins for arbitrary requests/data.
    ;; This theorem does not issue an implementation seal for the reversed circuit.
    (define seal (prove-design arbiter_definition fixed_transfers))
    (define view (fixed_transfers arbiter_definition #:transaction_view #t))
    (define sampled (for/hash ([(k obs) bad-out]) (values k (observation-value obs))))
    (define batch (sample-transaction seal view in sampled))
    (define-values (allowed _) (transaction-step seal view (hash) batch))
    (discharge 'reversed-winner-still-transports #t (&& (transition_step_validity bad) allowed)))
  (test-case "the sampled third grant follows the physical output, even without a request"
    (define view (grant_view_for 3 8))
    (define pins (hash "egress.ready" #t "ingress[0].valid" #t "ingress[0].ready" #t
                       "ingress[1].valid" #t "ingress[1].ready" #f
                       "ingress[2].valid" #f "ingress[2].ready" #t))
    (define (events p) (for/hash ([(k v) (sample_events view p)]) (values k v)))
    (check-equal? (events pins) (hash "ready" #t "request[0]" #t "request[1]" #t "grant[0]" #t "grant[2]" #t))
    (define-values (_ verdict) (replay_sample view #f pins))
    (check-false (hash-ref verdict "grant-2"))
    (check-false (hash-ref verdict "exclusive"))
    (check-false (hash-ref verdict "allowed"))
    (check-equal? (events (hash-set* pins "ingress[0].valid" #f "ingress[0].ready" #f
                                     "ingress[1].ready" #t "ingress[2].valid" #t "ingress[2].ready" #f))
                  (hash "ready" #t "request[1]" #t "grant[1]" #t "request[2]" #t)))
  (test-case "the generic runner rejects the reversed RTL, not just its different declaration name"
    ;; Bind the genuine spec once. The two DUTs have the same physical signature;
    ;; the runner must still sample the implementation it was asked to prove.
    (check-exn #rx"combinational/outputs not proved"
               (lambda () (prove-design bad_definition (mutant-plan Arbiter arbiter_definition)))))
  ;; An observer that reports the spec's answer cannot hide the faulty RTL's actual pin values.
  (check-exn #rx"combinational/physical-pins not proved"
             (lambda () (prove-leaf bad_definition arbiter_spec interface_prefixes
                                    (lambda (_ inputs)
                                      (define ref (spec-edge-at model (hash) inputs))
                                      (values (edge-outputs ref) (edge-events ref))))))
  (define (sample v0 d0 v1 d1 accept)
    (hash "ingress[0].valid" v0 "ingress[1].valid" v1 "egress.ready" accept "ingress[0].bits" d0 "ingress[1].bits" d1))
  (define (plain h) (for/hash ([(k v) h]) (values k v)))
  (define (concrete-spec s) (map plain (concrete_row s)))
  (define (concrete-rtl dut s)
    (define raw (interpret_snapshot dut (for/hash ([(k v) (pins s)]) (values k (bitvector->natural v)))))
    (define p (unpack-pins out_layout raw))
    (define (flag k) (= (hash-ref p k) 1))
    (define v (flag "egress.valid"))
    (define o (hash "ingress[0].ready" (flag "ingress[0].ready") "ingress[1].ready" (flag "ingress[1].ready") "egress.valid" v))
    (list (if v (hash-set* o "egress.bits" (hash-ref p "egress.bits") "chosen" (hash-ref p "chosen")) o)
          (for/hash ([k '("accepted[0]" "accepted[1]" "out")]
                     [fire (list (and (hash-ref s "ingress[0].valid") (flag "ingress[0].ready"))
                                 (and (hash-ref s "ingress[1].valid") (flag "ingress[1].ready")) (and v (hash-ref s "egress.ready")))]
                     [w (list (hash-ref s "ingress[0].bits") (hash-ref s "ingress[1].bits") (hash-ref p "egress.bits"))] #:when fire)
            (values k w))))

  (test-case "all 128 concrete samples replay against rspecsim, including absent idle payload"
    (for* ([v0 '(#f #t)] [v1 '(#f #t)] [accept '(#f #t)] [d0 (in-range 4)] [d1 (in-range 4)])
      (define s (sample v0 d0 v1 d1 accept))
      (check-equal? (concrete-rtl correct s) (concrete-spec s))))

  (test-case "SAT wrong-winner witness replays on defective RTL and rspecsim"
    (discharge 'faulty-mux-domain #t (transition_step_validity bad))
    (define result
      (solve (assert (&& (hash-ref in "ingress[0].valid") (hash-ref in "ingress[1].valid") (hash-ref in "egress.ready")
                         (! (bveq (hash-ref in "ingress[0].bits") (hash-ref in "ingress[1].bits")))
                         (! (view-agrees? bad-out (edge-outputs spec))) (! (view-agrees? bad-events (edge-events spec)))))))
    (check-true (sat? result))
    (define full (complete-solution result (symbolics (hash-values in))))
    (define s (for/hash ([(k x) in])
                (define v (evaluate x full))
                (values k (if (boolean? v) v (bitvector->natural v)))))
    (match-define (list good eg) (concrete-spec s))
    (match-define (list wrong ew) (concrete-rtl faulty s))
    (check-equal? (concrete-rtl correct s) (list good eg))
    (check-equal? (list (hash-ref good "chosen") (hash-ref wrong "chosen")) '(0 1))
    (check-equal? eg (hash "accepted[0]" (hash-ref s "ingress[0].bits") "out" (hash-ref s "ingress[0].bits")))
    (check-equal? ew (hash "accepted[1]" (hash-ref s "ingress[1].bits") "out" (hash-ref s "ingress[1].bits")))
    (check-not-equal? (hash-ref eg "out") (hash-ref ew "out"))))
