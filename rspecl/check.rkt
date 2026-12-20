#lang racket/base
#| Checks proof coverage, named counterexamples and concrete replay inventories. |#
;; SPDX-License-Identifier: Apache-2.0
(require json racket/list racket/string racket/match "discovery.rkt"
         (only-in "../rhodium/formal/spec-native.rkt" call-with-replay-cache)
         (only-in "trace-proof.rkt" check-event-trace)
         "replay.rkt" (only-in "replay.rhm" replay_cases) "runner.rkt" (submod "runner.rkt" diagnostics)
         (only-in "proof.rkt" exn:fail:binding? exn:fail:binding-reason
                  proof-conditions transaction-for?)
         (only-in "rtl-boundary.rhm" clocked_pin_schema)
         (only-in "../rhodium/formal/refinement.rkt"
                  exn:fail:infeasible? exn:fail:infeasible-phase
                  exn:fail:counterexample? exn:fail:counterexample-obligation
                  exn:fail:counterexample-inputs))
(provide run-matrix evaluate-coverage)

#| Check all specializations. Missing declarations are gaps; missing required goals or dependencies fail. |#
(define (evaluate-coverage rows required allowed)
  (define seen (remove-duplicates (filter-map goal-id (filter (lambda (r) (not (equal? (hash-ref r 'status) "deferred"))) rows))))
  (define missing (remove* seen required))
  (define checked
    (for/list ([row rows])
      (define id (goal-id row))
      (define ok?
        (case (hash-ref row 'status)
          [("proved" "deferred") #t]
          [("unspecified") (not (hash-has-key? row 'message))]
          [("conditional")
           (and id (equal? (hash-ref allowed (string->symbol id) #f) (hash-ref row 'conditions)))]
          [else #f]))
      (hash-set* row 'goal id 'accepted ok?)))
  (define gaps (filter (lambda (r) (and (equal? (hash-ref r 'status) "unspecified")
                                        (not (hash-has-key? r 'message)))) rows))
  (define failed (filter-not (lambda (r) (hash-ref r 'accepted)) checked))
  (define counts (for/fold ([counts (hasheq)]) ([r rows])
                   (hash-update counts (string->symbol (hash-ref r 'status)) add1 0)))
  (define distinct (remove-duplicates rows equal? #:key (lambda (r) (hash-ref r 'definition))))
  (hasheq 'passed (and (pair? seen) (null? missing) (null? failed))
          'definitions (length distinct) 'unspecified (length gaps)
          'occurrences (for/sum ([r distinct]) (length (hash-ref r 'instances)))
          'covered_occurrences (for/sum ([r distinct] #:when (goal-id r)) (length (hash-ref r 'instances)))
          'contract_occurrences
          (for/fold ([totals (hasheq)]) ([r checked] #:when (equal? (hash-ref r 'kind #f) "contract"))
            (hash-update totals (string->symbol (hash-ref r 'status))
                         (lambda (n) (+ n (length (hash-ref r 'instances)))) 0))
          'counts counts 'missing missing 'results checked))

#| Each argument is one CLI literal or a nonempty axis of literals, including keyword assignments. |#
(define (expand-arguments axes)
  (apply cartesian-product
         (for/list ([axis axes])
           (define choices (if (list? axis) axis (list axis)))
           (unless (and (pair? choices) (andmap string? choices))
             (error 'check "expected nonempty argument axes of strings"))
           choices)))

#| Each row is an independent product. Correlated parameters stay on the same row. |#
(define (configurations c)
  (define rows (hash-ref c 'rows (list (hash-ref c 'args '()))))
  (when (or (and (hash-has-key? c 'args) (hash-has-key? c 'rows))
            (not (and (list? rows) (pair? rows) (andmap list? rows))))
    (error 'check "expected args or nonempty rows of arguments"))
  (append-map expand-arguments rows))

#| Parse the shared file.rspl:export syntax for goals and child choices. |#
(define (reference name)
  (unless (string? name) (error 'check "expected file.rspl:export"))
  (or (regexp-match #px"^([^:]+[.]rspl):([^:]+)$" name)
      (error 'check "expected file.rspl:export, got ~a" name)))

#| Explicit goals select root exports, including alternative views and non-adjacent specs.
   Without goals the case retains exhaustive hierarchy discovery. |#
(define (selection c)
  (define goals (hash-ref c 'goals #f))
  (define children (hash-ref c 'children (hasheq)))
  (when (and (not goals) (not (hash-empty? children)))
    (error 'check "child choices require explicit root goals"))
  (if goals
      (begin
        (unless (and (list? goals) (pair? goals) (not (check-duplicates goals)))
          (error 'check "expected unique, nonempty root goals"))
        (append
         (append-map (lambda (goal) (cons "--goal" (cdr (reference goal)))) goals)
         (append* (for/list ([(site choice) children])
                    (list* "--child" (symbol->string site) (cdr (reference choice)))))))
      '()))

#| Match a single typed rejection at this root. A child failure, unknown solver
   answer, invalid declaration or unexpectedly successful proof cannot pass. |#
(define (expect-rejection top obligation prove)
  (define-values (recognize describe expected)
    (match obligation
      [(? string?) (values exn:fail:counterexample? exn:fail:counterexample-obligation obligation)]
      [(hash-table ('infeasible (? string? phase))) (values exn:fail:infeasible? exn:fail:infeasible-phase phase)]
      [(hash-table ('binding (? string? reason))) (values exn:fail:binding? exn:fail:binding-reason reason)]
      [(hash-table ('diagnostic (? string? message)))
       (values (lambda (e) (and (exn:fail? e) (not (exn:fail:counterexample? e))
                                (not (exn:fail:infeasible? e)) (not (exn:fail:binding? e))))
               exn-message message)]
      [_ (error 'check "expected an obligation, infeasible phase or binding rejection")]))
  (define e (with-handlers ([recognize values]) (prove) #f))
  (unless e (error 'check "expected ~a, proof succeeded" obligation))
  (unless (eq? (failure-subject e) top) (raise e))
  (define actual (describe e))
  (unless (equal? actual expected)
    (error 'check "expected ~a, got ~a" obligation actual))
  e)

#| Resolve proof and replay exports with the same path and identifier syntax. |#
(define (load-spec name)
  (match-define (list _ path id) (reference name))
  (dynamic-require (path->complete-path path) (string->symbol id)))

#| Regression fixtures export live definitions so nominal declarations can be
   bound to a good implementation while checking a miswired sibling. No seal
   from a retargeted proof is exposed or counted as positive coverage. |#
(define (check-fixture c args)
  (define fixture (hash-ref c 'fixture))
  (define file (path->complete-path (hash-ref c 'design)))
  (define binding (dynamic-require file (string->symbol fixture)))
  (define mutant (hash-ref c 'mutant #f))
  ;; A parameterized fixture elaborates both siblings together so their
  ;; child occurrences retain the same live specialization identities.
  (define-values (original top)
    (cond
      [(hash-has-key? c 'rows)
       (when mutant (error 'check "parameterized fixture already supplies its mutant"))
       (match-define (list reference dut) (apply binding args))
       (values reference dut)]
      [else (values binding (if mutant (dynamic-require file (string->symbol mutant)) binding))]))
  (define spec (load-spec (hash-ref c 'goal)))
  (define choices
    (for/hash ([(site name) (hash-ref c 'children (hasheq))])
      (values (string-split (symbol->string site) "/" #:trim? #f) (load-spec name))))
  (define reject (hash-ref c 'reject #f))
  (define monitor (hash-ref c 'reject_transactions #f))
  (define replay (hash-ref c 'replay #f))
  (unless (and (or reject monitor replay)
               (or reject monitor (hash-empty? choices))
               (andmap (lambda (k) (memq k '(id design fixture mutant goal children reject reject_transactions replay rows)))
                       (hash-keys c)))
    (error 'check "expected a fixture with named obligations or replay"))
  (when (or reject monitor)
    (for ([obligation (list reject monitor)] [only? '(#f #t)] #:when obligation)
      (define candidate (fixture-plan original top spec only?))
      (expect-rejection top obligation
        (lambda ()
          (prove-design top (lambda (_ #:proof_plan _request) candidate) #:implementations choices)))))
  (when replay
    (check-replay top spec original replay)))

#| Extract the exact declared public view for a successful contract. A theorem
   has no reusable transaction evidence and must never be supplied as a contract. |#
(define (plan-view plan)
  (match plan
    [(list* (or "leaf" "cycle-leaf") _ _ view _) view]
    [(list* (or "parent" "forward" "adjacent") view _) view]
    [(list* (or "cycle-parent" "project") _ view _) view]
    [_ #f]))

#| Each request describes a proof, never a pre-authorized result. Prepare all
   explicit dependencies outside the negative test's exception handler. Only
   identical requests within this scenario group share evidence. |#
(define (check-scenarios generate args)
  (define cache (make-hasheq))
  (define plans (make-hasheq))
  #| Return the live subject, plan and an unexecuted root proof. |#
  (define (prepare request)
    (match-define (list "evidence" original spec children source mutant only?) request)
    (define top (or mutant original))
    (define plan (hash-ref! plans request (lambda () (fixture-plan original top spec only?))))
    (define supplied (and children (for/hash ([(k child) children]) (values k (resolve child)))))
    (define from (and source (resolve source)))
    #| Preserve nominal bindings even when the run targets a faulty sibling. |#
    (define (declaration _ #:proof_plan _request) plan)
    (values top plan
            (lambda ()
              (cond [supplied (prove-design top declaration #:children supplied)]
                    [from (prove-design top declaration #:from from)]
                    [else (prove-design top declaration)]))))
  #| An expected rejection is never cached or made available as child evidence. |#
  (define (resolve request)
    (hash-ref! cache request
      (lambda ()
        (define-values (_top _plan prove) (prepare request))
        (prove))))
  #| Verify exact remaining assumptions and exercise the public seal access check. |#
  (define (check-success top plan result conditions)
    (unless (equal? (proof-conditions result) conditions)
      (error 'check "expected conditions ~a, got ~a" conditions (proof-conditions result)))
    (define view (plan-view plan))
    (when view
      (unless (eq? (transaction-for? result top view) (null? conditions))
        (error 'check "unexpected transaction evidence for this occurrence"))))
  (define cases (replay_cases generate args))
  (unless (pair? cases) (error 'check "expected at least one scenario"))
  (for ([scenario cases])
    (with-handlers ([exn:fail? (lambda (e) (error 'check "~a: ~a" (second scenario) (exn-message e)))])
      (match scenario
        [(list "proof" _ request reject conditions witness)
         (define-values (top plan prove) (prepare request))
         (cond
           [reject
            (define failure (expect-rejection top reject prove))
            (when witness
              (unless (exn:fail:counterexample-inputs failure) (error 'check "counterexample has no input sample"))
              (define traces (replay_cases witness (list (exn:fail:counterexample-inputs failure))))
              (unless (pair? traces) (error 'check "empty witness replay"))
              (for-each check-replay-case traces))]
           [else (check-success top plan (hash-ref! cache request prove) conditions)])]
        [(list "monitor" _ request rows)
         (define seal (resolve request))
         (check-event-trace seal (plan-view (hash-ref plans request)) rows)]
        [_ (check-replay-case scenario)]))))

#| Only the physical leaf names a root register bank. Child bindings stay fixed. |#
(define (fixture-plan original top spec only?)
  (define plan (spec original #:proof_plan #t))
  (if only? (transaction-plan plan)
      (match plan
        [(list* (or "leaf" "cycle-leaf") _ _) (list-set plan 1 (car (clocked_pin_schema top)))]
        [_ plan])))

#| Keep directed regressions separate from proof coverage, even when they use
   the same design and declaration. Report each failure and continue the run. |#
(define (fixture-result c args)
  (define start (current-inexact-monotonic-milliseconds))
  (define result
    (with-handlers ([exn:fail? (lambda (e) (hasheq 'status "failed" 'accepted #f 'message (exn-message e)))])
      (cond
        [(hash-has-key? c 'scenarios)
         (unless (andmap (lambda (k) (memq k '(id scenarios rows))) (hash-keys c))
           (error 'check "unexpected scenario field"))
         (check-scenarios (load-spec (hash-ref c 'scenarios)) args)]
        [else (check-fixture c args)])
      (hasheq 'status "checked" 'accepted #t)))
  (define fixture (hash-ref c 'fixture (hash-ref c 'id)))
  (define row
    (hash-set* result 'definition (hash-ref c 'mutant fixture) 'module fixture
               'instances '(".") 'target (hash-ref c 'goal (hash-ref c 'scenarios #f)) 'kind "regression" 'goal #f
               'milliseconds (inexact->exact (round (- (current-inexact-monotonic-milliseconds) start)))))
  (hasheq 'regression #t 'case (hash-ref c 'id) 'arguments args 'passed (hash-ref result 'accepted)
          'definitions 0 'occurrences 0 'covered_occurrences 0 'contract_occurrences (hasheq)
          'unspecified 0 'missing '() 'counts (hasheq (string->symbol (hash-ref row 'status)) 1)
          'results (list row)))

#| Keep correlated host parameters together and pass typed values directly to RSPECL. |#
(define (regression-rows c)
  (define rows (hash-ref c 'rows '(())))
  (unless (and (list? rows) (pair? rows) (andmap list? rows) (not (check-duplicates rows)))
    (error 'check "expected distinct argument rows"))
  rows)

#| Verify every case in one process, with fresh elaboration and a fresh proof cache per configuration. |#
(define (run-matrix file selected check)
  (define suite (call-with-input-file file read-json))
  (define tests? (hash-has-key? suite 'regressions))
  (when (and tests? (hash-has-key? suite 'cases)) (error 'check "keep regressions separate from proof cases"))
  (define cases (hash-ref suite (if tests? 'regressions 'cases)))
  (define ids (map (lambda (c) (hash-ref c 'id)) cases))
  (when (or (null? cases) (check-duplicates ids) (and selected (not (member selected ids))))
    (error 'check "empty, duplicate, or unknown suite case: ~a" selected))
  (define chosen (filter (lambda (c) (or (not selected) (equal? selected (hash-ref c 'id)))) cases))
  (if tests?
      (call-with-replay-cache
       (lambda ()
         (for*/list ([c chosen] [args (regression-rows c)])
           (eprintf "Checking ~a ~a\n" (hash-ref c 'id) args)
           (fixture-result c args))))
      (proof-cases suite chosen check)))

#| Expand only production proof cases into independent configurations. |#
(define (proof-cases suite cases check)
  (for*/list ([c cases]
              [parameters (configurations c)])
    (define id (hash-ref c 'id))
    (define required (append (hash-ref c 'goals '())
                             (hash-ref c 'required (lambda () (hash-ref suite 'required '())))))
    (unless (and (pair? required) (andmap string? required))
      (error 'check "case ~a needs explicit required goals" id))
    (define argv
      (append (list "--design" (hash-ref c 'design))
              (if (hash-has-key? c 'entry) (list "--entry" (hash-ref c 'entry)) '())
              (selection c)
              parameters))
    (eprintf "Checking ~a: ~a\n" id (string-join argv))
    (define result (evaluate-coverage (check argv (hash-ref suite 'limits (hasheq))) required (hash-ref c 'allow (hash-ref suite 'allow (hasheq)))))
    (hash-set* result 'case id 'arguments parameters)))
