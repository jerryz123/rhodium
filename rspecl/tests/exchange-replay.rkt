#lang rosette
;; SPDX-License-Identifier: Apache-2.0
(require racket/match (only-in "../rtl-boundary.rhm" clocked_pin_schema interface_prefixes transaction_parts)
         (only-in "../../rhodium/formal/spec.rhm" spec_snapshot) (only-in "../../rhodium/formal/snapshot.rhm" formal_snapshot)
         (only-in "../../rhodium/formal/port-types.rhm" leaf_layout) "../../rhodium/formal/engine.rkt"
         (only-in "../../rhodium/formal/refinement.rkt" pack-pins unpack-pins) "stall-replay.rhm")
(provide exchange rtl-stepper rtl-trace verdicts checked-stepper monitor-log)
(define (exchange declaration top)
  (match-define (list* "parent" _ _ (list "exchange" requirement) _) (declaration top #:proof_plan #t))
  requirement)

;; Execute the actual flattened RTL on concrete pins. Preserve assertion failures as replay observations.
(define (rtl-stepper top)
  (define plan (prepare_transition_snapshot (formal_snapshot top) "clock"))
  (match-define (list _ ins outs) (clocked_pin_schema top))
  (match-define (list il ol) (leaf_layout top (interface_prefixes top)))
  (define registers (for/hash ([r (transition_registers plan)]) (values (hash-ref r "name") 0)))
  (lambda (row)
    (define pins (for/hash ([(k v) row])
                   (values k (if (boolean? v) v (bv v (second (hash-ref ins k)))))))
    (define edge (step_transition plan registers (pack-pins il pins)))
    (set! registers (transition_step_state edge))
    (define outputs (unpack-pins ol (transition_step_outputs edge)))
    (list (for/fold ([all row]) ([(k v) outputs])
            ;; A concrete replay chooses zero for unspecified RAM read data. The
            ;; symbolic proof above this harness quantifies over every choice.
            (define x (if (concrete? v) v (evaluate v (complete-solution (sat) (symbolics v)))))
            (hash-set all k (if (equal? (hash-ref outs k) '("bool")) (bveq x (bv 1 1)) (bitvector->natural x))))
          (for/list ([o (transition_step_obligations edge)] #:unless (hash-ref o "condition"))
            (hash-ref o "label" "domain")))))

(define (rtl-trace top rows) (map (rtl-stepper top) rows))

;; Replays that expect no RTL assertions must fail before interpreting a bad edge as a transfer.
(define (checked-stepper top)
  (define tick (rtl-stepper top))
  (lambda (inputs)
    (match-define (list pins faults) (tick inputs))
    (unless (null? faults) (error 'rtl-replay "failed obligations: ~a" faults))
    pins))

;; Preserve concrete payloads (including zero) and the names of all failed guarantees.
(define (monitor-log top view rows)
  (define tick (checked-stepper top))
  (define history #f)
  (for/list ([row rows])
    (define pins (tick row))
    (define-values (next verdict) (replay_sample view history pins))
    (set! history next)
    (define failed (sort (for/list ([(k ok) verdict] #:unless (or ok (equal? k "allowed"))) k) string<?))
    (unless (equal? (hash-ref verdict "allowed") (null? failed))
      (error 'monitor-log "inconsistent verdict: ~a" verdict))
    (list (for/hash ([(k v) (sample_events view pins)]) (values k v)) failed)))

;; Run the executable monitor from its declared start on the physical trace. It independently predicts
;; acceptance and response data; a rejected batch does not advance its state.
(define (verdicts view trace)
  (define old #f)
  (define-values (sampler _monitor _ins _outs) (transaction_parts view))
  (define keys (hash-keys (hash-ref (spec_snapshot sampler) "inputs")))
  (for/list ([row trace])
    (define pins (for/hash ([k keys]) (values k (hash-ref (first row) k))))
    (define-values (next out) (replay_sample view old pins))
    (set! old next)
    out))
