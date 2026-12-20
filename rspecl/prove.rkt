#lang racket/base
#| Selects and reports RSPECL proofs over an elaborated design or a single exported constructor. |#
;; SPDX-License-Identifier: Apache-2.0

(require json racket/cmdline racket/list racket/match racket/path racket/string rhombus/parse
         (only-in "../rhodium/frontend/kernel.rhm" run_elaboration)
         (only-in "../rhodium/frontend/foundation.rhm" Bits)
         (only-in "../rhodium/formal/snapshot.rhm" formal_subject_top)
         "runner.rkt" "discovery.rkt" "check.rkt" (only-in "proof.rkt" proof-conditions))
(provide prove-arguments design-arguments)

(define-namespace-anchor anchor)

#| A circuit export can be a Rhombus expression macro, not a Racket value. Expand only the
   selected identifier; neither parameter values nor command-line text are evaluated as code. |#
(define (circuit-export path name)
  (parameterize ([current-namespace (namespace-anchor->empty-namespace anchor)])
    (namespace-require 'racket/base)
    (namespace-require 'rhombus/parse)
    (namespace-require `(rename (file ,(path->string (path->complete-path path))) selected ,(string->symbol name)))
    (eval '(rhombus-expression (group selected)))))

#| Decode the scalar generator arguments used by examples, including callable hardware Bits types. |#
(define (argument-value text)
  (match text
    ["true" #t] ["false" #f]
    [(regexp #px"^String:(.+)$" (list _ v)) (string->immutable-string v)]
    [(regexp #px"^-?[0-9]+$") (string->number text)]
    [(regexp #px"^Bits:([1-9][0-9]*)$" (list _ w)) ((rhombus-expression (group Bits)) (string->number w))]
    [_ (raise-user-error 'rspecl-prove "expected an integer, true, false, String:TEXT, or Bits:WIDTH; got ~a" text)]))

#| Bind each explicit implementation to exactly one relative occurrence path. |#
(define (add-choice! choices site path name)
  (define occurrence (string-split site "/" #:trim? #f))
  (when (or (null? occurrence) (member "" occurrence) (hash-has-key? choices occurrence))
    (raise-user-error 'rspecl-prove "empty or duplicate child path: ~a" site))
  (hash-set! choices occurrence (dynamic-require (path->complete-path path) (string->symbol name))))

#| Elaborate an exported circuit or ordinary host factory in one fresh design. |#
(define (construct rtl constructor parameters)
  (define positional '())
  (define named (make-hash))
  (for ([text parameters])
    (match text
      [(regexp #px"^([A-Za-z_][A-Za-z_0-9]*)=(.+)$" (list _ k v))
       (define kw (string->keyword k))
       (when (hash-has-key? named kw) (raise-user-error 'rspecl-prove "duplicate parameter: ~a" k))
       (hash-set! named kw (argument-value v))]
      [_ (set! positional (cons (argument-value text) positional))]))
  (define kws (sort (hash-keys named) keyword<?))
  (define make-circuit (circuit-export rtl constructor))
  (formal_subject_top
   (run_elaboration
    (lambda () (keyword-apply make-circuit kws (map (lambda (k) (hash-ref named k)) kws)
                              (reverse positional))))))

#| A config export can own arbitrary Rhombus construction, including its elaboration and top selection. |#
(define (design-arguments action argv #:limits [limits (hasheq)] #:report [report #f])
  (define design #f)
  (define entry #f)
  (define instance #f)
  (define family #f)
  (define theorem #f)
  (define spec #f)
  (define goals '())
  (define choices (make-hash))
  (define json? #f)
  (unless (member action '("list" "prove" "check")) (raise-user-error 'rspecl-prove "expected list, prove or check"))
  (define all? (equal? action "check"))
  (define prove? (or all? (equal? action "prove")))
  (command-line
   #:program (string-append "rspecl-prove " action) #:argv argv
   #:once-each
   [("--design") path "Design file (default export: program)" (set! design path)]
   [("--entry") name "Exported circuit or factory to elaborate instead of program" (set! entry name)]
   [("--instance") path "Exact relative path, e.g. front/a or . for the root" (set! instance path)]
   [("--module") name "All occurrences of this declared family" (set! family name)]
   [("--theorem") name "Check a named theorem instead of the contract" (set! theorem name)]
   [("--spec") path "Override the adjacent spec for the selected definition(s)" (set! spec path)]
   [("--json") "Emit structured results" (set! json? #t)]
   #:multi
   [("--goal") path name "Check a specific root spec or theorem export"
    (set! goals (cons (cons (path->complete-path path) name) goals))]
   [("--child") site path name "Choose a child implementation relative to each proof root"
    (add-choice! choices site path name)]
   #:args parameters
   (unless design (raise-user-error 'rspecl-prove "expected --design FILE"))
   (unless (or entry (null? parameters)) (raise-user-error 'rspecl-prove "parameters need --entry"))
   (when (and (not prove?) (or theorem (positive? (hash-count choices))))
     (raise-user-error 'rspecl-prove "--theorem and --child require prove"))
   (when (and (pair? goals) (not all?))
     (raise-user-error 'rspecl-prove "--goal requires check"))
   (when (and all? (or theorem instance family spec (and (null? goals) (positive? (hash-count choices)))))
     (raise-user-error 'rspecl-prove "check uses all discovered declarations; use prove for a selector"))
   (define rows
     (parameterize ([current-output-port (current-error-port)])
       (define top (if entry
                       (construct design entry parameters)
                       (formal_subject_top (dynamic-require (path->complete-path design) 'program))))
       (check-design top #:prove? prove? #:all? (and all? (null? goals)) #:goals (reverse goals)
                     #:limits limits #:instance instance #:module family
                     #:theorem theorem #:spec spec #:implementations choices)))
   (when report (report rows json?))
   rows))

#| Prove one concrete configuration. All choice paths are relative to the top; the runner still
   checks the selected implementation's seal against the contract declared by its parent. |#
(define (prove-arguments argv)
  (define spec-file #f)
  (define view #f)
  (define choices (make-hash))
  (command-line
   #:program "rspecl-prove" #:argv argv
   #:usage-help "For whole-design checks: rspecl-prove check --design FILE or --suite FILE"
                "For design discovery: rspecl-prove list --design FILE [--entry NAME] [options]"
                "For design proofs: rspecl-prove prove --design FILE [--instance PATH | --module NAME]"
   #:once-each
   [("--spec") path "RSPECL file (default: RTL path with .rspl extension)" (set! spec-file path)]
   [("--view") name "Exported spec (default: RTL constructor name)" (set! view name)]
   #:multi
   [("--child") site path name "Implementation spec for a shared child (site or nested/site, file, export)"
    (add-choice! choices site path name)]
   #:args (rtl constructor . parameters)
   (define top (construct rtl constructor parameters))
   (define spec (dynamic-require (path->complete-path (or spec-file (path-replace-extension rtl #".rspl")))
                                 (string->symbol (or view constructor))))
   (define conditions (proof-conditions (prove-design top spec #:implementations choices)))
   (printf "~a ~a against ~a (~a)~a\n" (if (null? conditions) "Proved" "Conditional")
           constructor (or view constructor) (string-join parameters ", ")
           (if (null? conditions) "" (string-append " under " (string-join conditions ", "))))))

#| Show all paths covered by each result and keep conditional proofs visibly distinct. |#
(define (report-results rows json?)
  (if json?
      (begin (write-json rows) (newline))
      (for ([row rows])
        (define conditions (hash-ref row 'conditions '()))
        (define theorems (hash-ref row 'theorems '()))
        (printf "~a  ~a (~a)  ~a" (hash-ref row 'status) (hash-ref row 'definition)
                (hash-ref row 'module) (string-join (hash-ref row 'instances) ", "))
        (unless (equal? (hash-ref row 'target) (hash-ref row 'module))
          (printf "  target: ~a" (hash-ref row 'target)))
        (unless (null? conditions) (printf "  requires: ~a" (string-join conditions ", ")))
        (unless (null? theorems) (printf "  theorems: ~a" (string-join theorems ", ")))
        (when (hash-ref row 'message #f) (printf "  ~a" (hash-ref row 'message)))
        (newline))))

#| Report each configuration and keep failures visible even when a later configuration succeeds. |#
(define (check-arguments args)
  (define json? (member "--json" args))
  (define configurations
    (if (member "--suite" args)
        (let ([file #f] [id #f])
          (command-line
           #:program "rspecl-prove check" #:argv args
           #:once-each
           [("--suite") path "Configuration inventory" (set! file path)]
           [("--case") name "One inventory entry" (set! id name)]
           [("--json") "Emit machine-readable coverage" (void)]
           #:args ()
           (run-matrix file id (lambda (argv limits) (design-arguments "check" argv #:limits limits)))))
        (list (evaluate-coverage (design-arguments "check" args) '() (hasheq)))))
  (cond
    [json? (write-json configurations) (newline)]
    [else
     (for ([c configurations])
       (if (hash-has-key? c 'regression)
           (printf "~a ~a: ~a\n" (hash-ref c 'case) (hash-ref c 'arguments)
                   (if (hash-ref c 'passed) "checked" "failed"))
           (printf "~a: ~a definitions, ~a occurrences, ~a missing specs, ~a\n"
                   (hash-ref c 'case "design") (hash-ref c 'definitions) (hash-ref c 'occurrences)
                   (hash-ref c 'unspecified) (hash-ref c 'counts)))
       (unless (null? (hash-ref c 'missing)) (printf "Missing goals: ~a\n" (hash-ref c 'missing)))
       (report-results (filter (lambda (r) (or (hash-ref r 'goal) (not (hash-ref r 'accepted))))
                               (hash-ref c 'results)) #f))])
  (unless (and (pair? configurations) (andmap (lambda (c) (hash-ref c 'passed)) configurations))
    (exit 1)))

(module+ main
  (require (only-in rosette current-solver) rosette/solver/smt/z3)
  ;; Avoid parsing long binary witness strings for wide signals. Use the same
  ;; reproducible solver seed as the wide induction regressions, only in the CLI.
  (current-solver (z3 #:options (hash ':pp.bv-literals 'false ':smt.random_seed 11)))
  (match (vector->list (current-command-line-arguments))
    [(list* "check" args) (check-arguments args)]
    [(list* (and action (or "list" "prove")) args)
     (define rows (design-arguments action args #:report report-results))
     (define allowed (if (equal? action "list") '("available" "unspecified" "unsupported") '("proved" "conditional")))
     (unless (andmap (lambda (r) (member (hash-ref r 'status) allowed)) rows) (exit 1))
     (when (ormap (lambda (r) (equal? (hash-ref r 'status) "conditional")) rows) (exit 2))]
    [args (prove-arguments args)]))
