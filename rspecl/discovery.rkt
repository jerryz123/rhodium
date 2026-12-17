#lang racket/base
#| Selects actual design occurrences and matches adjacent RSPECL declarations by nominal identity. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/dict racket/list racket/match racket/path racket/string
         "rtl-boundary.rhm" "runner.rkt" "proof.rkt"
         (only-in "../rhodium/frontend/kernel.rhm" checked_circuit_parameters)
         (only-in "../rhodium/formal/engine.rkt" exn:fail:formal:unsupported?))
(provide check-design goal-id)

(struct declaration (family kind name value))
(struct exn:fail:missing exn:fail ())

#| Read module-level declarations only; neither local helper functions nor arbitrary exports are specs. |#
(define (read-declarations path)
  (dynamic-require path #f)
  (define-values (values* syntaxes) (module->exports path))
  ;; Rhombus functions can be expression transformers in the ordinary phase-zero space.
  (define exports (append (dict-ref values* 0 '()) (dict-ref syntaxes 0 '())))
  (for/list ([binding (in-list exports)]
             #:do [(define name (car binding))
                   (define value (dynamic-require path name))
                   (define info (declaration_info value))]
             #:when info)
    (declaration (car info) (cadr info) (symbol->string name) value)))

#| A stable coverage identity never depends on the allocator's specialization suffix. |#
(define (goal-id row)
  (define source (hash-ref row 'spec #f))
  (and source (hash-ref row 'kind #f)
       (string-append (path->string (find-relative-path (current-directory) (simplify-path source)))
                      ":" (hash-ref row 'target))))

#| An explicit per-goal scalar ceiling is checked before expanding the monitor, never after failure. |#
(define (budget-message row limits)
  (define key (goal-id row))
  (and key
       (for/or ([(field limit) (hash-ref limits (string->symbol key) (hasheq))])
         (define actual (hash-ref (hash-ref row 'parameters) field))
         (unless (and (exact-positive-integer? limit) (exact-nonnegative-integer? actual))
           (error 'check "invalid budget for ~a.~a" key field))
         (and (> actual limit) (format "~a=~a exceeds budget ~a" field actual limit)))))

#| A cycle-only executable spec is not a refinement recipe. Do not call it as a proof. |#
(define (proof-capable? decl)
  (define-values (_ allowed) (procedure-keywords (declaration-value decl)))
  (or (not allowed) (memq '#:proof_plan allowed)))

#| Report only the detached scalar configuration, not any host objects or the private proof relation. |#
(define (public-config fields)
  (for/hasheq ([(name value) fields])
    (values (string->symbol name) (if (hash? value) (public-config value) value))))

#| Visit every real occurrence but inspect each definition's operations just once.
   The selected root is always proved standalone, never assuming that an ancestor drives its pins. |#
(define (check-design top #:prove? [prove? #f] #:all? [all? #f] #:limits [limits (hasheq)]
                      #:goals [requested '()]
                      #:instance [instance #f] #:module [family-name #f]
                      #:theorem [theorem #f] #:spec [spec #f] #:implementations [choices (hash)])
  (when (and instance family-name)
    (raise-user-error 'rspecl-prove "select either --instance or --module"))
  (define descriptions (make-hasheq))
  (define paths (make-hasheq))
  (define selected '())
  #| A definition can occur at many paths even inside a shared parent definition. |#
  (define (describe m) (hash-ref! descriptions m (lambda () (describe_definition m))))
  #| Select all specializations of a family or a single site, not merely the first matching name. |#
  (define (walk m path)
    (match-define (list name _ family _ children) (describe m))
    (when (cond [instance (equal? instance path)]
                [family-name (equal? family-name (or family name))]
                [(and prove? (not all?)) (eq? m top)]
                [else #t])
      (unless (hash-has-key? paths m) (set! selected (cons m selected)))
      (hash-update! paths m (lambda (ps) (cons path ps)) '()))
    (when (or family-name (and (not instance) (or all? (not prove?)))
              (and instance (not (equal? path instance))))
      (for ([site children])
        (define child-path (if (eq? m top) (car site) (string-append path "/" (car site))))
        (when (or (not instance) (equal? instance child-path)
                  (string-prefix? instance (string-append child-path "/")))
          (walk (cadr site) child-path)))))
  (walk top ".")
  (when (null? selected)
    (raise-user-error 'rspecl-prove "no matching occurrence: ~a" (or instance family-name)))
  (define files (make-hash))
  (define explicit (and spec (path->complete-path spec)))
  (when (and explicit (not (file-exists? explicit)))
    (raise-user-error 'rspecl-prove "no such spec: ~a" spec))
  #| An explicit file replaces discovery only at the selected roots, never for their children. |#
  (define (companion m [override #f])
    (define source (list-ref (describe m) 3))
    (or override (and source (path-replace-extension source #".rspl"))))
  #| A file may declare multiple contracts. A matching string alone is not a binding. |#
  (define (candidates m path)
    (define family (cadr (describe m)))
    (if (and family path (file-exists? path))
        (filter (lambda (d) (eq? family (declaration-family d)))
                (hash-ref! files path (lambda () (read-declarations path))))
        '()))
  #| Require one concrete constructor, with no fallback from a misspelled theorem to a contract. |#
  (define (choose ds target)
    (define matches
      (filter (lambda (d) (if target
                              (and (equal? "theorem" (declaration-kind d))
                                   (equal? target (declaration-name d)))
                              (equal? "contract" (declaration-kind d)))) ds))
    (when (> (length matches) 1) (error 'rspecl-prove "ambiguous declarations"))
    (and (pair? matches) (car matches)))
  #| Missing shared evidence is distinct from a failed induction or an invalid supplied seal. |#
  (define (resolve m)
    (define d (choose (candidates m (companion m)) #f))
    (unless d
      (raise (exn:fail:missing
              (format "no adjacent contract for ~a; supply --child" (car (describe m)))
              (current-continuation-marks))))
    (declaration-value d))
  (define certify (make-design-prover resolve))
  (append*
   (for/list ([m (in-list (reverse selected))])
    (match-define (list name identity family _ _) (describe m))
    (define override (and (or family-name instance (eq? top m)) explicit))
    (define path (companion m override))
    (define base (hasheq 'definition name 'module (or family name)
                         'instances (reverse (hash-ref paths m))
                         'parameters (if identity (public-config (checked_circuit_parameters m identity)) (hasheq))
                         'target (or theorem family name)
                         'spec (and path (file-exists? path) (path->string path))))
    #| Keep a failed specialization visible without dropping the other independent results. |#
    (define (problem e [context base])
      (hash-set* context 'status (cond [(exn:fail:formal:unsupported? e) "unsupported"]
                                    [(exn:fail:missing? e) "unspecified"]
                                    [else "failed"])
                      'message (exn-message e)))
    (with-handlers ([exn:fail? (compose list problem)])
      (define ds (if (null? requested) (candidates m path) '()))
      (define contract (choose ds #f))
      (define row
        (hash-set* base 'contract (and contract (declaration-name contract))
                   'theorems (sort (for/list ([t ds] #:when (equal? "theorem" (declaration-kind t)))
                                     (declaration-name t)) string<?)))
      (define goals
        (if (and all? (pair? ds))
            (sort ds string<? #:key declaration-name)
            (list (if theorem (choose ds theorem) contract))))
      ;; Alternate exports may be ordinary spec factories. The proof plan still has
      ;; to bind the real occurrence and pass the same certification as discovery.
      (for/list ([selection (if (pair? requested) requested goals)])
        (define source
          (if (pair? selection)
              (hash-set* row 'spec (path->string (car selection)) 'target (cdr selection))
              row))
        (with-handlers ([exn:fail? (lambda (e) (problem e source))])
          (define d
            (if (pair? selection)
                (let* ([value (dynamic-require (car selection) (string->symbol (cdr selection)))]
                       [info (declaration_info value)])
                  (when (and info (not (eq? identity (car info))))
                    (error 'check "wrong circuit for goal ~a" (cdr selection)))
                  (declaration identity (if info (cadr info) "contract") (cdr selection) value))
                selection))
          (define started (current-inexact-monotonic-milliseconds))
          (define target (if d (declaration-name d) (hash-ref base 'target)))
          (define owner (if (pair? selection)
                            (hash-set source 'contract (and (equal? (declaration-kind d) "contract") target))
                            row))
          (define goal (hash-set* owner 'target target 'kind (and d (declaration-kind d))))
          (define result
            (with-handlers ([exn:fail? (lambda (e) (problem e goal))])
              (cond
                [(and (not d) (or theorem (and override (null? ds))))
                 (error 'rspecl-prove "no matching ~a for ~a in ~a" (or theorem "contract") name path)]
                [(and (not d) (or prove? (null? ds))) (hash-set goal 'status "unspecified")]
                [(and d (not (proof-capable? d)))
                 (hash-set* goal 'status "unsupported" 'message "executable spec has no proof plan")]
                [(not prove?) (hash-set goal 'status "available")]
                [(budget-message goal limits)
                 => (lambda (reason) (hash-set* goal 'status "deferred" 'message reason))]
                [else
                 (when all? (eprintf "Proving ~a / ~a (~a occurrences)\n"
                                     name target (length (hash-ref goal 'instances))))
                 (define evidence (certify m (declaration-value d) #:implementations choices))
                 (define conditions (proof-conditions evidence))
                 (hash-set* owner 'status (if (null? conditions) "proved" "conditional")
                            'conditions conditions)])))
          (hash-set* result 'target target 'kind (and d (declaration-kind d))
                     'milliseconds (inexact->exact (round (- (current-inexact-monotonic-milliseconds) started))))))))))
