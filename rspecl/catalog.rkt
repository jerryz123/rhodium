#lang racket/base
#| Indexes reachable RTL definitions and their adjacent RSPECL declarations without loading a solver. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/dict racket/list racket/match racket/path racket/string "rtl-boundary.rhm")
(provide select-definitions choose (struct-out declaration) proof-capable? map-contracts certify-packed-leaf)

(struct declaration (family kind name value cycle?))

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
    (declaration (car info) (cadr info) (string->immutable-string (symbol->string name)) value (caddr info))))

#| Executable models with no proof plan can run without claiming a refinement. |#
(define (proof-capable? decl)
  (define-values (_ allowed) (procedure-keywords (declaration-value decl)))
  (or (not allowed) (memq '#:proof_plan allowed)))

#| Require one concrete constructor, with no fallback from a misspelled theorem to a contract. |#
(define (choose ds target)
  (define matches
    (filter (lambda (d) (if target
                            (and (equal? "theorem" (declaration-kind d))
                                 (equal? target (declaration-name d)))
                            (equal? "contract" (declaration-kind d)))) ds))
  (when (> (length matches) 1) (error 'rspecl-prove "ambiguous declarations"))
  (and (pair? matches) (car matches)))

#| Keep the occurrence inventory and declaration cache local to one traversal.
   Shared definitions have a single description but retain every instance path. |#
(define (select-definitions top #:root-only? [root-only? #f]
                            #:instance [instance #f] #:module [family-name #f])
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
                [root-only? (eq? m top)]
                [else #t])
      (unless (hash-has-key? paths m) (set! selected (cons m selected)))
      (hash-update! paths m (lambda (ps) (cons path ps)) '()))
    (when (or family-name (and (not instance) (not root-only?))
              (and instance (not (equal? path instance))))
      (for ([site children])
        (define child-path (if (eq? m top) (car site) (string->immutable-string (string-append path "/" (car site)))))
        (when (or (not instance) (equal? instance child-path)
                  (string-prefix? instance (string-append child-path "/")))
          (walk (cadr site) child-path)))))
  (walk top ".")
  (when (null? selected)
    (raise-user-error 'rspecl-prove "no matching occurrence: ~a" (or instance family-name)))
  (define files (make-hash))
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
  (values (reverse selected) describe (lambda (m) (reverse (hash-ref paths m))) companion candidates))

#| Inspect each specialization independently. An unusable companion must not
   prevent an RTL fallback or hide declarations below that occurrence. |#
(define (map-contracts top inspect failed)
  (define-values (selected describe paths companion candidates) (select-definitions top))
  #| Resolve a shared child using the same definitions and companion cache as discovery. |#
  (define (resolve child)
    (define d (choose (candidates child (companion child)) #f))
    (unless d (error 'simulation "missing child implementation for ~a" (car (describe child))))
    (declaration-value d))
  ;; Finish conditional leaves after all producers have been inspected.
  ;; Keep both stages under the same per-definition error policy.
  (define pending
    (for/list ([m selected])
      (match-define (list name _ family _ _) (describe m))
      (define instances (paths m))
      #| Retain the exact specialization for a failed discovery or proof. |#
      (define (failure e)
        (failed name (or family name) instances (string->immutable-string (exn-message e))))
      (define result
        (with-handlers ([exn:fail? failure])
          (define d (choose (candidates m (companion m)) #f))
          #| Only explicit requests for execution load Rosette. |#
          (define (certify plan sites)
            ((dynamic-require '(submod (lib "rspecl/runner.rkt") simulation) 'certified-model)
             m plan sites resolve))
          (inspect m name (or family name) instances d certify)))
      (lambda ()
        (with-handlers ([exn:fail? failure])
          (if (procedure? result) (result) result)))))
  (for/list ([finish pending]) (finish)))

#| Only an explicit execution request needs Rosette. Ordinary coverage and
   RTL compilation must work without loading the solver or proof runner. |#
(define (certify-packed-leaf top plan [producer #f] [pin #f])
  ((dynamic-require '(submod (lib "rspecl/runner.rkt") simulation) 'certified-packed-leaf) top plan producer pin))
