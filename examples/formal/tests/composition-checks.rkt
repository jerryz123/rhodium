#lang rosette
;; Shared wiring-boundary checks for same-run compositional proof fixtures.
;; SPDX-License-Identifier: Apache-2.0

(require (only-in racket/base [equal? host-equal?]) racket/match)
(provide fixed-plan mutant-plan discharge require-feasible without-child-proofs)

(define ((fixed-plan plan) _ #:proof_plan _request) plan)

;; Reuse the intended declaration while the runner checks the actual mutant definition.
(define (mutant-plan spec reference #:root [root #f])
  (define plan (spec reference #:proof_plan #t))
  (fixed-plan (if root (list-set plan 1 root) plan)))

;; Keep the real plan and public views but make the referenced proof recipes unavailable.
(define (without-child-proofs spec top)
  (define ((public-only child-spec) child #:transaction_view [public? #f] #:proof_plan [plan? #f])
    (unless (and public? (not plan?)) (error 'without-child-proofs "attempted to reprove a child"))
    (child-spec child #:transaction_view #t))
  (define plan
    (match (spec top #:proof_plan #t)
      [(list "traces" #f subject source cases)
       (list "traces" #f subject (public-only source) cases)]
      [(list "parent" view bindings req links domain)
       (list "parent" view
             (for/hash ([(site binding) bindings])
               (values site (list (first binding) (public-only (second binding)))))
             req links domain)]))
  (fixed-plan plan))

;; Stop on SAT or UNKNOWN, rather than restricting the search by an unproved assumption.
(define (discharge name premise goal)
  (unless (host-equal? (vc) vc-true) (error 'composition-proof "~a: unexpected ambient VC" name))
  (define answer (solve (assert (&& premise (! goal)))))
  (unless (unsat? answer) (error 'composition-proof "~a not discharged: ~a" name answer)))
(define (require-feasible premise)
  (unless (sat? (solve (assert premise))) (error 'composition-proof "infeasible or unknown proof domain")))
