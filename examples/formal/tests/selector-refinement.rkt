#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit
         racket/match
         "selector-binding.rhm"
         "../../../rhodium/formal/refinement.rkt"
         (only-in "../../../rspecl/tests/exchange-replay.rkt" checked-stepper)
         "../../../rspecl/proof.rkt"
         (only-in "../../../rspecl/runner.rkt" prove-design)
         (only-in "composition-checks.rkt" mutant-plan)
         (only-in "capture-mutants.rhdl" arbitrated_capture capture_gate raw_capture duplicate_capture
                  arbiter_definition circular_grants registered_routed registered_duplicate)
         (only-in "../arbiter.rspl" Arbiter queue_transfers arbitrated_transfers)
         (only-in "../granted-selector.rspl" RegisteredLaneSelector RegisteredRoutedSelector)
         (only-in "../gated-capture.rspl" GatedCapture ArbitratedCapture arbitrated_capture_zero zero_gate)
         (prefix-in faulty: "capture-derivation.rspl"))

;; Vary one input or projection obligation and retain the production RTL relation.
(define (check-leaf top spec #:cycle [model #f] #:view [candidate #f])
  (match-define (list "leaf" root cycle view projection hints) (spec top #:proof_plan #t))
  (prove-design top
    (lambda (_ #:proof_plan _request)
      (list "leaf" root (or model cycle) (or candidate view) projection hints))))

;; Extract a counterexample only for the expected obligation. Never accept a different solver failure.
(define (failed-input goal prove!)
  (define failure (with-handlers ([exn:fail:input-contract? values]) (prove!)))
  (check-equal? (exn:fail:input-contract-goal failure) goal)
  (exn:fail:input-contract-inputs failure))

;; The failed obligation is local to the router output, with arbitrary upstream grants.
;; Drive the corresponding real winner through the arbiter to reproduce it from the top.
(define (duplicate-witness top spec mutant)
  (define w (failed-input "lanes/exclusive" (lambda () (prove-design mutant (mutant-plan spec top)))))
  (for ([k '("router.route_a" "lanes.enable_a" "lanes.enable_b")]) (check-true (hash-ref w k)))
  (define swap (hash-ref w "swap"))
  (hash "accept" #t "request_a" (not swap) "request_b" swap "swap" swap
        "word_a" 1 "word_b" 2 "reset" (hash-ref w "reset")))

(define (certify-registered model)
  (check-leaf registered_lane RegisteredLaneSelector #:cycle model))

(test-case "conditional clocked evidence needs feasible reset and active phases and a valid successor"
  (check-exn #rx"reset: infeasible or unknown domain" (lambda () (certify-registered (registered_variant "never-reset"))))
  (check-exn #rx"preservation: infeasible or unknown domain" (lambda () (certify-registered (registered_variant "only-reset"))))
  (check-exn #rx"preservation/successor not proved" (lambda () (certify-registered (registered_variant "unrestricted")))))

(test-case "duplicated clocked grant replays off reset; exactly the same enables are legal on reset"
  (define s (duplicate-witness registered_routed RegisteredRoutedSelector registered_duplicate))
  (check-false (hash-ref s "reset"))
  (define clear (hash-set s "reset" #t))
  (define hold (hash-set s "accept" #f))
  (check-equal? (registered_trace #t (list clear hold)) '(#f 0))
  (check-exn #rx"violated spec input assumption: exclusive" (lambda () (registered_trace #t (list clear s))))
  (check-equal? (registered_trace #f (list clear s hold)) (list #f 0 (hash-ref s "word_a"))))

(test-case "without the gate assumption the selector rejects an actual double enable"
  (define w (failed-input "lanes/exclusive" (lambda () (prove-design capture_gate faulty:GatedCapture))))
  (for ([k '("grant_a" "grant_b" "capture" "lanes.enable_a" "lanes.enable_b")]) (check-true (hash-ref w k)))
  (check-false (hash-ref w "reset"))
  (check-false (hash-ref w "lanes.reset")))

(test-case "exclusive grants do not excuse capturing the losing payload"
  (check-exn #rx"step/successor not proved"
             (lambda () (prove-design arbitrated_capture faulty:crossed_payload))))

(define gate-contract (prove-design capture_gate GatedCapture))
(define strong-grants (prove-design arbiter_definition Arbiter))
(define (without-source-proof specification)
  (lambda (top #:proof_plan requested?)
    (match-define (list "project" _ target history) (specification top #:proof_plan requested?))
    (list "project" (lambda (_top #:proof_plan _requested?) (error 'projection "reopened the sealed source"))
          target history)))
(define gate-bit-contract (prove-design capture_gate (without-source-proof zero_gate) #:from gate-contract))
(define bit-children (hash "gate" gate-bit-contract "arb" strong-grants))

(test-case "projection retains capture_exclusive; one bit cannot recover nonzero values"
  (define view (zero_gate capture_gate #:transaction_view #t))
  (check-equal? (hash-keys (transaction-input-premises gate-bit-contract view)) '("capture_exclusive"))
  (check-exn #rx"requires discharge" (lambda () (transaction-step gate-bit-contract view (hash) (hash))))
  (check-exn #rx"project-reset/initial not proved"
             (lambda () (prove-design capture_gate faulty:wrong_reset_projection #:from gate-contract)))
  (check-exn #rx"project-step/previous-on-capture not proved"
             (lambda () (prove-design capture_gate faulty:reverse_gate #:from gate-bit-contract)))
  (check-exn #rx"step/previous-on-capture not proved"
             (lambda () (prove-design arbitrated_capture faulty:exact_from_bit #:children bit-children))))

(test-case "an exclusive but otherwise unconstrained producer admits the gate but cannot prove winner readback"
  (define weak (check-leaf arbiter_definition Arbiter #:view (faulty:Arbiter arbiter_definition #:transaction_view #t)))
  (check-exn #rx"expected certified evidence for this transaction view"
             (lambda () (prove-design arbitrated_capture arbitrated_capture_zero #:children (hash "arb" weak "gate" gate-contract))))
  (check-exn #rx"step/previous-was-zero not proved"
             (lambda () (prove-design arbitrated_capture (faulty:check_winner faulty:Arbiter #f) #:children (hash "arb" weak "gate" gate-contract)))))

(test-case "raw or duplicated enables fail at the gate, even with a correct gate seal"
  (for ([top (list raw_capture duplicate_capture eager_capture)]
        [spec (list faulty:RawCapture (mutant-plan ArbitratedCapture arbitrated_capture) ArbitratedCapture)])
    (define w (failed-input "gate/capture_exclusive" (lambda () (prove-design top spec))))
    (for ([k '("gate.grant_a" "gate.grant_b" "gate.capture")]) (check-true (hash-ref w k)))
    (check-false (hash-ref w "reset"))
    (define pins (for/hash ([k '("request_a" "request_b" "word_a" "word_b" "capture" "reset")])
                   (values k (hash-ref w k))))
    (check-exn #rx"violated spec input assumption: capture_exclusive"
               (lambda () (capture_trace top (list (hash-set pins "reset" #t) pins))))
    (check-equal? (capture_trace top (list (hash-set pins "reset" #t) (hash-set pins "capture" #f))) '(#f 0))))

(test-case "eager ready is legal arbitration, not an exclusive capture enable"
  (define combined (prove-design arbiter_definition arbitrated_transfers))
  (define transfers (prove-design arbiter_definition (without-source-proof queue_transfers) #:from combined))
  (check-exn #rx"project-combinational/exclusive not proved"
             (lambda () (prove-design arbiter_definition faulty:reverse_grants #:from transfers)))
  (check-exn #rx"same RTL occurrence"
             (lambda () (prove-design arbiter_definition queue_transfers #:from gate-bit-contract)))
  ;; A deterministic idle witness makes the externally visible consequence reproducible.
  (define idle (hash "reset" #f "request_a" #f "request_b" #f "capture" #t "word_a" 1 "word_b" 2))
  (define samples (list (hash-set idle "reset" #t) idle (hash-set idle "capture" #f)))
  (check-equal? (capture_trace arbitrated_capture samples) '(#f 0 0))
  (check-exn #rx"violated spec input assumption: capture_exclusive" (lambda () (capture_trace eager_capture samples)))
  (for ([top (list arbitrated_capture eager_capture)] [expected '(0 3)])
    (define trace (map (checked-stepper top) samples))
    (check-equal? (hash-ref (last trace) "selected") expected)))

(test-case "two conditional grant monitors cannot admit one another on the same edge"
  (check-exn #rx"circular same-edge transaction premise"
             (lambda () (prove-design circular_grants faulty:CircularGrants))))

(test-case "inverting the one-bit relation fails reset after the gate premise has been discharged"
  (check-exn #rx"reset/initial not proved"
             (lambda () (prove-design arbitrated_capture (faulty:check_winner Arbiter #t)))))
