#lang rosette
;; Certify out-of-order completion and in-order retirement with only local state and the queue contract.
;; SPDX-License-Identifier: Apache-2.0

(require rackunit "../refinement.rkt" "composition-checks.rkt"
         (only-in "../../../rspecl/runner.rkt" prove-design prove-design-cycle)
         (only-in "../../../examples/formal/two-tag-rob.rspl" TwoTagROB stable_retirement)
         (only-in "composition-binding.rhm" rob faulty_rob swapped_rob unchecked_rob)
         (only-in "../engine.rkt" prepare_transition_snapshot symbolic_transition_state step_transition
                  transition_step_state transition_step_validity transition_step_outputs)
         (only-in "arbiter-queue-binding.rhm" rob_case rob_replay)
         (only-in "arbiter-queue-order.rkt" verified-arbiter-queue-at))

(test-case "a tag cannot be reissued while live, and only its own completion unlocks the oldest tag"
  (define-values (correct _reference tags) (rob_case))
  (define (admit cut) (prepare-proved-wiring cut (list (verified-arbiter-queue-at 2))))
  (check-exn #rx"no evidence for RTL specialization" (lambda () (prepare-proved-wiring correct '())))
  (define plan (admit correct))
  (define s (symbolic-cut-state plan))
  (check-equal? (sort (hash-keys s) string<?) '("@local" "order"))
  (check-equal? (sort (hash-keys (hash-ref s "@local")) string<?) '("busy_a" "busy_b" "done_a" "done_b" "gen_a" "gen_b" "saved_a" "saved_b"))
  (check-equal? (hash-keys (hash-ref s "order")) '("pending"))
  (prove-design-cycle rob TwoTagROB)
  (define candidate (cycle-candidate TwoTagROB rob))
  (check-exn #rx"reset/bank_[ab] not proved" (lambda () (prove-design-cycle unchecked_rob candidate)))
  (check-exn #rx"preservation/successor not proved" (lambda () (prove-design-cycle faulty_rob candidate)))
  ;; The same implementation passes if we observe only the tag, not its payload.
  (prove-design-cycle swapped_rob (cycle-candidate TwoTagROB rob tags))
  (check-exn #rx"preservation/outputs not proved" (lambda () (prove-design-cycle swapped_rob candidate))))

;; Independent physical RTL replay; the inductive proof above never snapshots the child's registers.
(define (runner variant)
  (define-values (snapshot in out) (rob_replay variant))
  (define rtl (prepare_transition_snapshot snapshot "clock"))
  (define state (symbolic_transition_state rtl))
  (lambda (#:reset [reset #f] #:a [a #f] #:b [b #f] #:ca [ca #f] #:cb [cb #f] #:ga [ga #f] #:gb [gb #f]
           #:va [va (bv 0 2)] #:vb [vb (bv 0 2)] #:ready [ready #f])
    (define x (hash "reset" reset "issue_a" a "issue_b" b "complete_a" ca "complete_b" cb "complete_gen_a" ga "complete_gen_b" gb
                    "result_a" va "result_b" vb "retire.ready" ready))
    (define e (step_transition rtl state (pack-pins in x)))
    (set! state (transition_step_state e))
    (discharge 'rtl-defined #t (transition_step_validity e))
    (for/hash ([(k v) (unpack-pins out (transition_step_outputs e))]) (values k (if (equal? k "retire_result") v (bveq v (bv 1 1)))))))

(define (port p k) (hash-ref p k))
(define (offer p tag-b?) (&& (port p "retire.valid") (equal? (port p "retire.bits") tag-b?)))

(test-case "A then B; B completes first and cannot retire A"
  (for ([faulty? '(#f #t)])
    (define tick (runner (if faulty? "any-done" "correct")))
    (tick #:reset #t)
    (define first (tick #:a #t #:b #t))
    (define second (tick #:a #t #:b #t))
    (define completing (tick #:cb #t #:ready #t))
    (define waiting (tick #:ready #t))
    (discharge 'issue #t (&& (port first "grant_a") (! (port first "grant_b"))
                            (! (port second "grant_a")) (port second "grant_b")))
    (discharge 'completion-not-bypassed #t (! (port completing "retire.valid")))
    (if faulty?
        (discharge 'early-retirement-of-A #t (offer waiting #f))
        (let* ([mark (tick #:ca #t #:ready #t)] [stall (tick #:a #t #:b #t)]
               [a (tick #:a #t #:ready #t)] [b (tick #:a #t #:ready #t)] [again (tick #:ready #t)])
          (discharge 'blocked-until-head-completes #t (&& (! (port waiting "retire.valid")) (! (port mark "retire.valid"))))
          (discharge 'ordered-stall-drain-reuse #t
                     (&& (offer stall #f) (! (port stall "grant_a")) (! (port stall "grant_b"))
                         (offer a #f) (! (port a "grant_a")) (offer b #t) (port b "grant_a")
                         (! (port again "retire.valid"))))))))

(test-case "a stalled completed head keeps its tag and first result for arbitrary next traffic"
  (prove-design rob stable_retirement))

(test-case "reverse completions B=3 then A=1; stalls, duplicate completions and swapped output banks"
  (for ([swapped? '(#f #t)])
    (define tick (runner (if swapped? "swapped" "correct")))
    (tick #:reset #t)
    (tick #:a #t)
    (tick #:b #t)
    (tick #:cb #t #:vb (bv 3 2))
    (define blocked (tick #:ca #t #:va (bv 1 2) #:ready #t))
    (define stalled (tick #:ca #t #:va (bv 2 2) #:cb #t #:vb (bv 0 2)))
    (define held (tick))
    (define a (tick #:ready #t))
    (define b (tick #:ready #t))
    (discharge 'tags-and-results #t
               (&& (! (port blocked "retire.valid"))
                   (for/fold ([ok #t]) ([p (list stalled held a)])
                     (&& ok (offer p #f) (bveq (port p "retire_result") (bv (if swapped? 3 1) 2))))
                   (offer b #t) (bveq (port b "retire_result") (bv (if swapped? 1 3) 2))))))

(test-case "late A0 cannot complete A1; identical wire tokens alias after wrap"
  (for ([broken? '(#f #t)])
    (define tick (runner (if broken? "ignore-generation" "correct")))
    (tick #:reset #t)
    (define a0 (tick #:a #t))
    (tick #:ca #t #:ga #f #:va (bv 2 2))
    (define first (tick #:ready #t))
    (define a1 (tick #:a #t))
    (tick #:ca #t #:ga #f #:va (bv 3 2))
    (define late (tick #:ready #t))
    (discharge 'adjacent-tokens #t
               (&& (port a0 "grant_a") (! (port a0 "issue_gen"))
                   (offer first #f) (bveq (port first "retire_result") (bv 2 2))
                   (port a1 "grant_a") (port a1 "issue_gen")))
    (if broken?
        (discharge 'stale-corrupts-reused-tag #t (&& (offer late #f) (bveq (port late "retire_result") (bv 3 2))))
        (let* ([matching (tick #:ca #t #:ga #t #:va (bv 1 2))]
               [good (tick #:ready #t)] [a2 (tick #:a #t)]
               [_echo (tick #:ca #t #:ga #f #:va (bv 3 2))] [wrap (tick #:ready #t)])
          (discharge 'reject-before-match #t
                     (&& (! (port late "retire.valid")) (! (port matching "retire.valid"))
                         (offer good #f) (bveq (port good "retire_result") (bv 1 2))))
          ;; A duplicate from the original A0 has exactly the bits of a current A2 response.
          (discharge 'one-bit-alias #t
                     (&& (port a2 "grant_a") (! (port a2 "issue_gen"))
                         (offer wrap #f) (bveq (port wrap "retire_result") (bv 3 2))))))))
