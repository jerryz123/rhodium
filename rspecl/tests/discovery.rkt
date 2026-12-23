#lang racket/base
;; SPDX-License-Identifier: Apache-2.0
(require rackunit racket/runtime-path racket/list racket/file json "../prove.rkt" "../check.rkt")
(define-runtime-path root "../..")

(define rtl "rspecl/tests/parallel-monitors.rhdl")
(define spec "rspecl/tests/parallel-monitors.rspl")
(define (query action rtl constructor . args)
  (parameterize ([current-directory root])
    (design-arguments action (list* "--design" rtl "--entry" constructor args))))

(module+ test
  (require (only-in "parallel-monitors.rhdl" mark_pair)
           (only-in "parallel-monitors.rspl" ParallelMarks)
           (only-in "../runner.rkt" make-design-prover))
  (require (only-in "parallel-monitors.rspl" quiet_claim conditional_transfer)
           (only-in "../replay.rkt" check-replay)
           (only-in "../proof.rkt" proof-conditions)
           (only-in "spec-dsl-fixture.rhdl" qualified_top))
  (define certify (make-design-prover #f))
  (test-case "cycle-only evidence retains input assumptions and checks the live physical pin"
    (define proof (certify qualified_top (conditional_transfer #f)))
    (check-equal? (proof-conditions proof) '("accepting"))
    (check-exn #rx"combinational/outputs not proved"
               (lambda () (certify qualified_top (conditional_transfer #t)))))
  (test-case "pin-only replay still checks the predictor and requires a monitor for event expectations"
    (define trace (hasheq 'pins '("offered" "ready") 'rows '((#f #t) (#t #t))))
    (define (run wrong? data)
      (check-replay qualified_top (conditional_transfer wrong?) qualified_top data))
    (check-not-exn (lambda () (run #f trace)))
    (check-exn #rx"edge 1 transfer" (lambda () (run #t trace)))
    (check-exn #rx"missing transaction monitor"
               (lambda () (run #f (hash-set trace 'events (list (hash) (hash)))))))
  (test-case "reference inertness needs a Boolean guard, a possible pulse and identical results"
    (define (claim mode) (lambda () (certify qualified_top (quiet_claim mode))))
    (check-not-exn (claim "idle"))
    (check-exn #rx"ready/outputs not proved" (claim "wrong"))
    (check-exn #rx"ready: infeasible domain" (claim "vacuous"))
    (check-exn #rx"expected a Boolean predicate for ready" (claim "untyped")))
  (test-case "exact and interval refinements reject bad transitions, reset seeds and history"
    (define (run name view fault)
      (parameterize ([current-directory root])
        (prove-arguments (list "--spec" spec "--view" view "rspecl/tests/spec-dsl-fixture.rhdl" name fault))))
    (check-not-exn (lambda () (run "DelayProbe" "DelayProbe" "false")))
    (check-exn #rx"cycle/update" (lambda () (run "DelayProbe" "DelayProbe" "true")))
    (check-exn #rx"reset/initial" (lambda () (run "DelayProbe" "false_seed" "false")))
    (check-not-exn (lambda () (run "PulseProbe" "pulse" "false")))
    (check-exn #rx"interval/done" (lambda () (run "PulseProbe" "pulse" "true")))
    (check-exn #rx"interval/delayed" (lambda () (run "PulseProbe" "wrong_history" "false"))))
  (define choices (make-hash))
  (define first-seal (certify mark_pair ParallelMarks #:implementations choices))
  (check-eq? first-seal (certify mark_pair ParallelMarks #:implementations (hash)))
  (hash-set! choices '("bogus") ParallelMarks)
  (check-exn #rx"unknown implementation" (lambda () (certify mark_pair ParallelMarks #:implementations choices)))
  (check-eq? first-seal (certify mark_pair ParallelMarks))

  (define (pairs action . args) (apply query action rtl "ParallelMarks" args))
  (define (probes action . args) (apply query action rtl "ProbePair" args))
  (define (status rows) (map (lambda (r) (hash-ref r 'status)) rows))
  ;; A bad export must not hide the other goals in the same specialization.
  (define explicit (query "check" rtl "StickyMark" "--goal" spec "misspelled" "--goal" spec "initially_clear"))
  (check-equal? (status explicit) '("failed" "proved"))
  (check-equal? (map (lambda (r) (hash-ref r 'target)) explicit) '("misspelled" "initially_clear"))
  (check-false (hash-ref (evaluate-coverage explicit '() (hash)) 'passed))
  (define same (probes "prove" "--module" "ParamProbe" "--spec" spec "1" "1"))
  (check-equal? (status same) '("proved"))
  (check-equal? (hash-ref (first same) 'instances) '("first" "second"))
  (define different (probes "prove" "--module" "ParamProbe" "--spec" spec))
  (check-equal? (status different) '("proved" "proved"))
  ;; Discovery reports scalar budgets, not the private fault or the host string default.
  (check-equal? (for/list ([r different]) (hash-ref r 'parameters))
                (list (hasheq 'seed 1 'offset 2 'enabled #f) (hasheq 'seed 2 'offset 3 'enabled #f)))
  (check-equal? (status (pairs "prove" "--child" "b" spec "StickyMark")) '("failed"))
  (check-equal? (status (pairs "prove")) '("proved"))
  (check-equal? (status (probes "prove" "--instance" "first")) '("unspecified"))
  (check-equal? (status (probes "prove" "--instance" "first" "--spec" spec)) '("proved"))
  (check-equal? (status (pairs "prove" "--spec" "rspecl/tests/spec-exports-fixture.rspl")) '("failed"))
  (check-exn #rx"no matching occurrence" (lambda () (pairs "prove" "--instance" "bad")))
  (check-exn #rx"no matching occurrence" (lambda () (pairs "list" "--module" "Wrong")))
  (check-equal? (hash-ref (first (pairs "list" "--instance" "a")) 'theorems) '("initially_clear"))
  (check-equal? (status (pairs "prove" "--instance" "a" "--theorem" "initially_clear")) '("proved"))
  (check-equal? (status (pairs "prove" "--instance" "a" "--theorem" "absent")) '("failed"))
  (parameterize ([current-directory root])
    (define series-rows (pairs "check"))
    (define pair-goals (for/list ([name '("ParallelMarks" "StickyMark" "ToggleMark" "initially_clear")])
                         (string-append spec ":" name)))
    (define coverage (evaluate-coverage series-rows pair-goals (hash)))
    (check-true (hash-ref coverage 'passed))
    (check-equal? (hash-ref (hash-ref coverage 'counts) 'proved) 4)
    (check-equal? (hash-ref coverage 'occurrences) 3)
    (check-equal? (hash-ref coverage 'contract_occurrences) (hasheq 'proved 3))
    (check-exn #rx"all discovered" (lambda () (pairs "check" "--instance" "first")))
    (check-false (hash-ref (evaluate-coverage (probes "prove" "--instance" "first") '() (hash)) 'passed))
    (check-false (hash-ref (evaluate-coverage series-rows (cons "missing:theorem" pair-goals) (hash)) 'passed))
    (define conditional-id (string-append spec ":shared_mark"))
    (define small (query "check" rtl "StickyMark" "--goal" spec "shared_mark"))
    (check-equal? (status small) '("conditional"))
    (check-equal? (hash-ref (first small) 'conditions) '("requirement:once"))
    (define (review condition)
      (evaluate-coverage small (list conditional-id) (hash (string->symbol conditional-id) (list condition))))
    (check-false (hash-ref (review "requirement:other") 'passed))
    (check-false (hash-ref (evaluate-coverage small '() (hash)) 'passed))
    (check-true (hash-ref (review "requirement:once") 'passed))
    (define deferred
      (design-arguments "check" (list "--design" "rspecl/tests/spec-dsl-fixture.rhdl" "--entry" "ParamProbe"
                                      "--goal" spec "ParamProbe" "4")
                        #:limits (hash (string->symbol (string-append spec ":ParamProbe")) (hasheq 'seed 3))))
    (check-equal? (status deferred) '("deferred"))
    (define report (evaluate-coverage (append series-rows deferred) pair-goals (hash)))
    (check-true (hash-ref report 'passed))
    (check-equal? (hash-ref report 'contract_occurrences) (hasheq 'proved 3 'deferred 1))
    (check-false (hash-ref (evaluate-coverage (append series-rows deferred) (list (string-append spec ":ParamProbe")) (hash)) 'passed))))

(module+ test
  (parameterize ([current-directory root])
    (define args (list "--view" "shared_pair" rtl "ParallelMarks"))
    (check-exn #rx"shared child contract requires supplied evidence" (lambda () (prove-arguments args)))
    (check-exn #rx"unknown implementation occurrence"
               (lambda () (prove-arguments (append (list "--child" "mistyped" spec "StickyMark") args))))
    (check-exn #rx"exact public contract"
               (lambda () (prove-arguments (append (list "--child" "a" spec "StickyMark") args))))))

;; An expected counterexample must come from this root and this obligation.
(module+ test
  (test-case "negative fixtures reject accidental passes, child failures and wrong labels"
    (parameterize ([current-directory root])
      (define file (make-temporary-file "rspecl-regressions-~a.json"))
      (define base
        (hasheq 'design rtl 'fixture "mark_pair"
                'goal (string-append spec ":ParallelMarks")
                'reject "step/successor"))
      (define faulty (hash-set base 'mutant "crossed_marks"))
      (define pins '("reset" "mark"))
      (define drive (hasheq 'pins pins 'rows '((#t #f) (#f #t) (#f #f))))
      (define (expect id field xs)
        (hasheq 'id id 'design rtl 'fixture "mark_leaf"
                'goal (string-append spec ":shared_mark")
                'replay (hash-set drive field xs)))
      (define (scenario name)
        (hasheq 'id name 'scenarios (string-append spec ":" name)))
      (define cases
        (list (hash-set base 'id "good")
              (hash-set* faulty 'id "label" 'reject "preservation/outputs")
              (hash-set* base 'id "child" 'reject "step/successor"
                         'children (hasheq 'a (string-append spec ":inverted_choice")))
              (hash-set* faulty 'id "wrong-kind" 'reject (hasheq 'infeasible "preservation"))
              (expect "short" 'outputs (list (hash)))
              (expect "bad-pin" 'outputs (list (hash) (hash) (hasheq 'marked #f)))
              (expect "bad-assertion" 'assertions '(() () ("missing")))
              (expect "bad-requirement" 'requirements '(() () ("stable-payload")))
              (scenario "failed_setup")
              (scenario "wrong_conditions")
              (scenario "vacuous_trace")
              (scenario "incomplete_table")
              (scenario "impossible_value")
              (expect "held" 'outputs (list (hash) (hash) (hasheq 'marked #t)))
              (hash-set faulty 'id "correct")))
      (dynamic-wind
        (lambda ()
          (call-with-output-file file #:exists 'truncate
            (lambda (port) (write-json (hasheq 'regressions cases) port))))
        (lambda ()
          (define results (run-matrix file #f void))
          (define failures
            '(#rx"proof succeeded" #rx"got step/successor" #rx"step/successor not proved"
              #rx"step/successor not proved" #rx"one entry in outputs per edge" #rx"edge 2 marked"
              #rx"edge 2 assertions" #rx"edge 2 requirements" #rx"step/successor not proved"
              #rx"expected conditions" #rx"infeasible domain" #rx"model-table/coverage not proved"
              #rx"cannot establish"))
          (check-equal? (map (lambda (c) (hash-ref c 'passed)) results)
                        (append (make-list (length failures) #f) '(#t #t)))
          (for ([result results] [pattern failures])
            (check-regexp-match pattern (hash-ref (car (hash-ref result 'results)) 'message))))
        (lambda () (delete-file file))))))
