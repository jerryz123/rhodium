#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit racket/match "stall-replay.rhm"
         (only-in "offer-register-claim.rspl" dut offer_at cycle_row [OfferRegister StableClaim])
         (only-in "../../../examples/formal/offer-register.rspl" OfferRegister replace_and_drain)
         (only-in "../../../rspecl/runner.rkt" prove-design)
         (only-in "../../../rspecl/rtl-boundary.rhm" interface_prefixes)
         (only-in "../snapshot.rhm" formal_snapshot)
         (only-in "../wiring.rhm" leaf_layout)
         (only-in "../refinement.rkt" pack-pins unpack-pins)
         (only-in "../engine.rkt" prepare_transition_snapshot transition_registers step_transition
                  transition_step_validity transition_step_outputs transition_step_state))

(module+ test
  (define seal (prove-design dut OfferRegister))
  (define bad-view (StableClaim dut #:transaction_view #t))
  (for ([width '(1 2 8)])
    (test-case (format "physical sampler reads actual ~a-bit pins, including an offered zero" width)
      (define sampled (OfferRegister (offer_at width) #:transaction_view #t))
      (define high (arithmetic-shift 1 (sub1 width)))
      (define pins (hash "reset" #f "update.valid" #t "update.bits" 0 "egress.ready" #t
                         "egress.valid" #t "egress.bits" high))
      (define (sample p) (for/hash ([(k v) (sample_events sampled p)]) (values k v)))
      (check-equal? (sample pins) (hash "installed" 0 "offered" high "delivered" high))
      (check-equal? (sample (hash-set* pins "egress.ready" #f "egress.bits" 0))
                    (hash "installed" 0 "offered" 0))
      (check-equal? (sample (hash-set pins "egress.valid" #f)) (hash "installed" 0))
      (check-equal? (sample (hash-set pins "reset" #t)) (hash "reset" #t))))
  (test-case "simultaneous delivery and replacement, using only the public seal"
    (prove-design dut replace_and_drain #:from seal))

  (test-case "OfferRegister cannot issue the stable-offer seal"
    (check-exn #rx"adjacent-pair/.*not proved" (lambda () (prove-design dut StableClaim))))

  (test-case "reset, install A, replace stalled A with B, then deliver B and replace it with C"
    (define plan (prepare_transition_snapshot (formal_snapshot dut) "clock"))
    (match-define (list ins outs) (leaf_layout dut (interface_prefixes dut)))
    (define start (for/hash ([r (transition_registers plan)]) (values (hash-ref r "name") 0)))
    ;; Reset, update?, update bits, ready, expected pre-edge word (#f = absent), stable payload verdict.
    (define rows '((#t #t 3 #t #f #t) (#f #t 1 #f #f #t)
                   (#f #t 2 #f 1 #t) (#f #f 0 #f 2 #f)
                   (#f #t 3 #t 2 rejected) (#f #f 0 #t 3 rejected) (#f #f 0 #t #f rejected)))
    (for/fold ([regs start] [state #f] [history #f] #:result (void)) ([row rows])
      (match-define (list rst put incoming ready expected stable?) row)
      (define pins (hash "reset" rst "update.valid" put "update.bits" incoming "egress.ready" ready))
      (define edge (step_transition plan regs (pack-pins ins pins)))
      (check-true (transition_step_validity edge))
      (define out (unpack-pins outs (transition_step_outputs edge)))
      (define raw-valid (= 1 (bitvector->natural (hash-ref out "egress.valid"))))
      (define word (bitvector->natural (hash-ref out "egress.bits")))
      (define offered (and (not rst) raw-valid))
      (check-equal? (and offered word) expected)
      (define-values (observations events next) (cycle_row state pins))
      (define (plain h) (for/hash ([(k v) h]) (values k v)))
      (check-equal? (plain observations) (cond [rst (hash)] [offered (hash "egress.valid" #t "egress.bits" word)]
                                              [else (hash "egress.valid" #f)]))
      (check-equal? (plain events)
                    (let ([updates (if (and (not rst) put) (hash "installed" incoming) (hash))])
                      (if (and offered ready) (hash-set updates "delivered" word) updates)))
      ;; The strong claim has no legal continuation after it rejects B. Finish replaying
      ;; the real RTL and the valid spec, without treating rejected history as a predecessor.
      (define after
        (unless (eq? stable? 'rejected)
          (define-values (h verdict)
            (replay_sample bad-view history (hash "reset" rst "egress.ready" ready "egress.valid" raw-valid "egress.bits" word)))
          (check-true (hash-ref verdict "stable-valid"))
          (check-equal? (hash-ref verdict "stable-payload") stable?)
          h))
      (values (transition_step_state edge) next after))))
