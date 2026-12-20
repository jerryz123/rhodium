#lang rosette
;; Challenge the RSPECL recorder proof with a valid-only mutant and replay the stalled offer.
;; SPDX-License-Identifier: Apache-2.0

(require rackunit "composition-checks.rkt"
         "two-tag-rob-transactions.rkt" "../../../rspecl/proof.rkt"
         (only-in "../../../examples/formal/two-tag-rob.rspl" TwoTagROB)
         (only-in "../../../examples/formal/logged-two-tag-rob.rspl" LoggedTwoTagROB)
         (only-in "../../../rspecl/runner.rkt" prove-design-cycle)
         (only-in "composition-binding.rhm" logged_rob valid_only_logged_rob rob pin_layout)
         (only-in "../snapshot.rhm" formal_snapshot)
         (only-in "../engine.rkt" prepare_transition_snapshot symbolic_transition_state step_transition
                  transition_step_state transition_step_validity transition_step_outputs)
         (only-in "../refinement.rkt" pack-pins unpack-pins))

(define view (TwoTagROB rob #:transaction_view #t))
;; Independent full-RTL replay, not a premise of the inductive proof. Outputs are pre-edge.
(define (replay-first-stall top faulty?)
  (define layouts (pin_layout top))
  (define rtl (prepare_transition_snapshot (formal_snapshot top) "clock"))
  (define state (symbolic_transition_state rtl))
  (define (tick #:reset [rst #f] #:issue [issue #f] #:complete [complete #f] #:ready [ready #f])
    (define inputs (hash "reset" rst "issue_a" #f "issue_b" issue "complete_a" #f "complete_b" complete
                         "complete_gen_a" #f "complete_gen_b" #f "result_a" (bv 0 2) "result_b" (bv 3 2)
                         "retire.ready" ready))
    (define e (step_transition rtl state (pack-pins (first layouts) inputs)))
    (set! state (transition_step_state e))
    (discharge 'replay-defined #t (transition_step_validity e))
    (unpack-pins (second layouts) (transition_step_outputs e)))
  (define (bit out k) (bveq (hash-ref out k) (bv 1 1)))
  (tick #:reset #t)
  (define issue (tick #:issue #t))
  (discharge 'grant-b #t (&& (bit issue "grant_b") (! (bit issue "issue_gen"))))
  (tick #:complete #t)
  (define stall (tick))
  (discharge 'first-stall #t (&& (bit stall "retire.valid") (! (bit stall "has_commit"))
                                 (bit stall "retire.bits") (bveq (hash-ref stall "retire_result") (bv 3 2))))
  (define transfer (tick #:ready #t))
  (discharge 'before-handshake #t (&& (bit transfer "retire.valid") (equal? faulty? (bit transfer "has_commit"))))
  (define after (tick))
  (discharge 'after-handshake #t (&& (bit after "has_commit") (bit after "last_tag")
                                     (bveq (hash-ref after "last_payload") (bv 3 2)))))

(module+ test
  (test-case "logged ROB: reset, capture completed oldest on transfer, otherwise hold"
    (prove-design-cycle logged_rob LoggedTwoTagROB))
  (test-case "valid-only recorder violates hold on a non-transfer"
    (check-exn #rx"preservation/successor not proved"
               (lambda () (prove-design-cycle valid_only_logged_rob (cycle-candidate LoggedTwoTagROB logged_rob)))))
  (test-case "a seal for a ROB cannot substitute for its internal order queue"
    (check-exn #rx"transaction evidence does not match the RTL occurrence"
               (lambda () (transaction-cut rob "order" verified-rob-transactions view))))
  (test-case "physical replay from reset: first stalled B=3 is not a commit"
    (replay-first-stall logged_rob #f)
    (replay-first-stall valid_only_logged_rob #t)))
