#lang rosette
;; Supply the proved ROB contract and exercise its physical bindings and negative fixtures.
;; SPDX-License-Identifier: Apache-2.0

(require racket/match
         rackunit
         "composition-checks.rkt"
         (only-in "../../../rspecl/runner.rkt" prove-design)
         "../../../rspecl/proof.rkt"
         (only-in "../two-tag-rob.rspl" TwoTagROB)
         "../../../rhodium/formal/spec-engine.rkt"
         (only-in "../../../rhodium/formal/spec.rhm" spec_snapshot)
         (only-in "rob-mutants.rhdl" rob faulty_rob unchecked_rob swapped_rob noncanonical_rob order_queue
                  pin_layout logged_rob valid_only_logged_rob miswired_logged_rob renamed_logged_rob)
         (only-in "../arbiter-queue.rspl" ArbiterQueue)
         (only-in "rob-negatives.rspl" faulty_generation_view)
         (only-in "../../../rhodium/formal/refinement.rkt" pack-pins unpack-pins view-agrees?)
         (only-in "../../../rhodium/formal/snapshot.rhm" formal_snapshot)
         (only-in "../../../rhodium/formal/engine.rkt" prepare_transition_snapshot symbolic_transition_state
                  step_transition transition_step_state transition_step_validity transition_step_outputs)
         (only-in "../logged-two-tag-rob.rspl" LoggedTwoTagROB))

(define view (TwoTagROB rob #:transaction_view #t))
(module+ test
  (define cuts (hash "order" (prove-design order_queue ArbiterQueue)))
  (test-case "losing generation fails the public guarantee during certification"
    (check-exn #rx"grant-generation-pair not proved"
               (lambda () (prove-transaction rob (faulty_generation_view view) cuts))))
  (for ([top (list faulty_rob unchecked_rob swapped_rob noncanonical_rob)]
        [goal '(#rx"completed-before-retirement" #rx"step/successor" #rx"retired-payload" #rx"step/successor")])
    (check-exn goal (lambda () (prove-transaction top view cuts)))))

;; Replay the real RTL from reset, independently of the contract proof.
(define (runner top)
  (match-define (list in out) (pin_layout top))
  (define rtl (prepare_transition_snapshot (formal_snapshot top) "clock"))
  (define state (symbolic_transition_state rtl))
  (lambda (#:reset [reset #f] #:a [a #f] #:b [b #f] #:ca [ca #f] #:cb [cb #f] #:ga [ga #f] #:gb [gb #f]
           #:va [va (bv 0 2)] #:vb [vb (bv 0 2)] #:ready [ready #f])
    (define x (hash "reset" reset "issue_a" a "issue_b" b "complete_a" ca "complete_b" cb "complete_gen_a" ga "complete_gen_b" gb
                    "result_a" va "result_b" vb "retire.ready" ready))
    (define e (step_transition rtl state (pack-pins in x)))
    (set! state (transition_step_state e))
    (discharge 'rtl-defined #t (transition_step_validity e))
    (for/hash ([(k v) (unpack-pins out (transition_step_outputs e))])
      (values k (if (member k '("retire_result" "last_payload")) v (bveq v (bv 1 1)))))))

(define (port p k) (hash-ref p k))
(define (offer p tag-b?) (&& (port p "retire.valid") (equal? (port p "retire.bits") tag-b?)))

(test-case "A then B; B completes first and cannot retire A"
  (for ([faulty? '(#f #t)])
    (define tick (runner (if faulty? faulty_rob rob)))
    (tick #:reset #t)
    (define first (tick #:a #t #:b #t))
    (define second (tick #:a #t #:b #t))
    (define completing (tick #:cb #t #:ready #t))
    (define waiting (tick #:ready #t))
    (discharge 'issue #t (&& (port first "grant_a") (! (port first "grant_b"))
                            (! (port second "grant_a")) (port second "grant_b")))
    (discharge 'completion-not-bypassed #t (! (port completing "retire.valid")))
    (discharge 'only-head-can-retire #t
               (if faulty? (offer waiting #f) (! (port waiting "retire.valid"))))))

(test-case "a stalled completed head keeps its tag and first result for arbitrary next traffic"
  (define model (TwoTagROB rob))
  (define ref (spec_snapshot model))
  (define old (symbolic-spec-edge ref))
  (define inputs (edge-inputs (symbolic-spec-edge ref)))
  (define next (spec-edge-at ref (edge-next old) inputs))
  (define (pin edge name) (observation-value (hash-ref (edge-outputs edge) name)))
  (define stall (&& (edge-legal old) (! (hash-ref (edge-inputs old) "reset"))
                    (pin old "retire.valid") (! (hash-ref (edge-inputs old) "retire.ready"))
                    (! (hash-ref inputs "reset"))))
  (require-feasible stall)
  (discharge 'stable-offer stall
             (&& (edge-defined old) (edge-defined next) (pin next "retire.valid")
                 (equal? (pin old "retire.bits") (pin next "retire.bits"))
                 (bveq (pin old "retire_result") (pin next "retire_result")))))

(test-case "reverse completions B=3 then A=1; stalls, duplicate completions and swapped output banks"
  (for ([swapped? '(#f #t)])
    (define tick (runner (if swapped? swapped_rob rob)))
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
    (define tick (runner (if broken? unchecked_rob rob)))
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

;; Retirement recorder: verify the actual occurrence and handshake.

(define logged-view (LoggedTwoTagROB logged_rob #:transaction_view #t))
(define verified-logged-transactions (prove-design logged_rob LoggedTwoTagROB))

(module+ test
  (define candidate (mutant-plan LoggedTwoTagROB logged_rob))
  (test-case "renaming changes only the private occurrence binding"
    (check-exn #rx"transaction evidence does not match the RTL occurrence"
               (lambda () (prove-design renamed_logged_rob candidate)))
    (check-false (transaction-for? verified-logged-transactions renamed_logged_rob logged-view)))
  (test-case "an offered but stalled retirement cannot advance the recorder"
    (check-exn #rx"step/successor not proved"
               (lambda () (prove-design valid_only_logged_rob candidate))))
  (test-case "dropping a forwarded generation fails wiring even with correct capture logic"
    (check-exn #rx"child-wiring/forwarded-batch not proved"
               (lambda () (prove-design miswired_logged_rob candidate)))))

;; Independent full-RTL replay, not a premise of the inductive proof. Outputs are pre-edge.
(define (replay-first-stall top faulty?)
  (define tick (runner top))
  (tick #:reset #t)
  (define issue (tick #:b #t))
  (discharge 'grant-b #t (&& (port issue "grant_b") (! (port issue "issue_gen"))))
  (tick #:cb #t #:vb (bv 3 2))
  (define stall (tick))
  (discharge 'first-stall #t (&& (port stall "retire.valid") (! (port stall "has_commit"))
                                 (port stall "retire.bits") (bveq (hash-ref stall "retire_result") (bv 3 2))))
  (define transfer (tick #:ready #t))
  (discharge 'before-handshake #t (&& (port transfer "retire.valid") (equal? faulty? (port transfer "has_commit"))))
  (define after (tick))
  (discharge 'after-handshake #t (&& (port after "has_commit") (port after "last_tag")
                                     (bveq (hash-ref after "last_payload") (bv 3 2)))))

(module+ test
  (test-case "parent cycle predictions forward the ROB and record only its pre-edge handshake"
    (define parent (symbolic-spec-edge (spec_snapshot (LoggedTwoTagROB logged_rob))))
    (define child-model (spec_snapshot (TwoTagROB rob)))
    (define (rob-state state)
      (for/hash ([k (in-hash-keys (hash-ref child-model "state"))]) (values k (hash-ref state k))))
    (define old (edge-state parent))
    (define next (edge-next parent))
    (define inputs (edge-inputs parent))
    (define child (spec-edge-at child-model (rob-state old) inputs))
    (define pins (edge-outputs child))
    (define (pin k) (observation-value (hash-ref pins k)))
    (define reset (hash-ref inputs "reset"))
    (define take (&& (! reset) (pin "retire.valid") (hash-ref inputs "retire.ready")))
    (define valid (hash-ref old "recorded"))
    (define tag (hash-ref old "recorded_tag"))
    (define data (hash-ref old "recorded_data"))
    (define expected-pins
      (hash-set (hash-set (hash-set pins "has_commit" (observation #t valid))
                          "last_tag" (observation valid tag))
                "last_payload" (observation valid data)))
    (discharge 'predict-and-record (edge-legal parent)
               (&& (edge-defined parent) (edge-defined child)
                   (view-agrees? expected-pins (edge-outputs parent))
                   (view-agrees? (edge-events child) (edge-events parent))
                   (equal? (rob-state next) (edge-next child))
                   (equal? (hash-ref next "recorded") (&& (! reset) (|| valid take)))
                   (=> (hash-ref next "recorded")
                       (&& (equal? (hash-ref next "recorded_tag") (if take (pin "retire.bits") tag))
                           (bveq (hash-ref next "recorded_data") (if take (pin "retire_result") data)))))))
  (test-case "physical replay from reset: first stalled B=3 is not a commit"
    (replay-first-stall logged_rob #f)
    (replay-first-stall valid_only_logged_rob #t)))
