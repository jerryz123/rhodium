#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit "../../../rspecl/proof.rkt" "../../../rspecl/runner.rkt" "parallel-monitors.rspl"
         (only-in "../../../rspecl/rtl-boundary.rhm" refinement_parts)
         (only-in "stall-replay.rhm" replay_histories)
         (only-in "composition-binding.rhm" mark_leaf toggle_leaf mark_pair crossed_marks))

(module+ test
  (define leaf (prove-transaction mark_leaf (StickyMark mark_leaf #:transaction_view #t) (hash)))
  (define toggle (prove-transaction toggle_leaf (ToggleMark toggle_leaf #:transaction_view #t) (hash)))
  (define children (hash "a" leaf "b" toggle))
  (define view (ParallelMarks mark_pair #:transaction_view #t))
  (define result (prove-transaction mark_pair view children))
  (test-case "identity is only a candidate: a toggle does not refine sticky state"
    (define correct (implicit_mark #f))
    (check-true (transaction-for? (prove-design mark_leaf correct) mark_leaf (correct mark_leaf #:transaction_view #t)))
    (check-exn #rx"different cycle and monitor histories" (lambda () (prove-design mark_leaf (implicit_mark #f #t))))
    (check-exn #rx"cycle-view-step/successor not proved" (lambda () (prove-design mark_leaf (implicit_mark #t)))))
  (test-case "private choice resolution does not constrain a client's future histories"
    (define contract (optional_mark #f))
    (define view (contract mark_leaf #:transaction_view #t))
    (define seal (prove-design mark_leaf contract))
    (check-exn #rx"step/successor not proved" (lambda () (prove-design mark_leaf (optional_mark #t))))
    (define-values (init step) (transaction-pin-machine seal mark_leaf view))
    (define (next cursor marked)
      (define-values (admitted edges) (step cursor (hash "reset" #f "mark" #f) (hash "marked" marked)))
      (check-true admitted)
      (remove-duplicates (map cdr (filter car edges))))
    (define alternatives (next init #f))
    (check-equal? (length alternatives) 2)
    (define after-set (remove-duplicates (append-map (lambda (c) (next c #t)) alternatives)))
    (check-equal? (length after-set) 1)
    (check-equal? (next (car after-set) #f) '())
    (define (replay old marked)
      (replay_histories view old (hash "reset" #f "marked" marked)))
    (define-values (a first?) (replay #f #f))
    (define-values (b second?) (replay a #t))
    (define-values (c third?) (replay b #f))
    (check-true (&& first? second? (! third?))))
  (test-case "one history, independent exchange verdicts"
    (define contract (shared_mark mark_leaf #:transaction_view #t))
    (define-values (init step) (transaction-pin-machine (prove-design mark_leaf shared_mark) mark_leaf contract))
    (define (sample cursor marked)
      (define-values (legal? edges) (step cursor (hash "reset" #f "mark" #t) (hash "marked" marked)))
      (values legal? (caar edges) (cdar edges)))
    (define-values (first? wrong? _) (sample init #t))
    (check-true first?)
    (check-false wrong?)
    (define-values (accepted? correct? next) (sample init #f))
    (check-true (&& accepted? correct?))
    (define-values (repeat? held? unused) (sample next #t))
    (check-false repeat?)
    (check-true held?))
  (test-case "a shared flag cannot waive initial or next-history agreement"
    (define contract (shared_mark mark_leaf #:transaction_view #t))
    (define (altered initial?)
      (prove-transaction mark_leaf contract (hash) #:requires (list "exchange" (altered_premise mark_leaf initial?))))
    (check-exn #rx"shared history requires identical" (lambda () (altered #t)))
    (check-exn #rx"shared-history/seen not proved" (lambda () (altered #f))))
  (test-case "direct child fields lower to the same relation and checks as typed history aliases"
    (define inferred (inferred_pair view))
    (check-equal? (cddr (refinement_parts inferred mark_pair #f))
                  (cddr (refinement_parts view mark_pair #f)))
    (check-true (transaction-for? (prove-transaction mark_pair inferred children) mark_pair inferred)))
  (test-case "the design runner needs neither FIFO-specific state nor an external child map"
    (check-true (transaction-for? (prove-design mark_pair ParallelMarks) mark_pair view))
    (define correct (clocked_mark #f #f))
    (check-true (transaction-for? (prove-design mark_leaf correct) mark_leaf (correct mark_leaf #:transaction_view #t)))
    (check-exn #rx"reset/successor not proved" (lambda () (prove-design mark_leaf (clocked_mark #t #f))))
    (check-exn #rx"reset/outputs not proved" (lambda () (prove-design mark_leaf (clocked_mark #f #t)))))
  (test-case "independent public histories: either or both occurrences can be marked after reset"
    (check-true (transaction-for? result mark_pair view))
    (for* ([a '(#f #t)] [b '(#f #t)])
      (define (batch reset a b marked-a marked-b)
        (hash "reset" (event-value reset #t) "mark_a" (event-value a #t) "mark_b" (event-value b #t)
              "marked_a" (event-value marked-a #t) "marked_b" (event-value marked-b #t)))
      (define-values (init? empty)
        (transaction-step result view (hash "left_seen" #t "right_seen" #t) (batch #t #f #f #t #t)))
      (define-values (mark? next) (transaction-step result view empty (batch #f a b #f #f)))
      (define-values (read? held) (transaction-step result view next (batch #f #f #f a b)))
      (check-true (&& init? mark? read?))
      (check-equal? held (hash "left_seen" a "right_seen" b))
      (define-values (again? twice) (transaction-step result view held (batch #f a b a b)))
      (check-true again?)
      (check-equal? twice (hash "left_seen" a "right_seen" #f))))
  (test-case "wiring the right toggle to mark_a breaks its next-history relation"
    (check-exn #rx"step/successor not proved"
               (lambda () (prove-transaction crossed_marks (ParallelMarks crossed_marks #:transaction_view #t) children))))
  (test-case "a seal for the other monitor is not interchangeable despite identical pins"
    (check-exn #rx"expected certified evidence" (lambda () (prove-transaction mark_pair view (hash "a" toggle "b" leaf)))))
  (test-case "every actual occurrence needs evidence"
    (check-exn #rx"evidence for each declared occurrence"
               (lambda () (prove-transaction mark_pair view (hash "a" leaf))))))
