#lang racket/base
#| Elaborates and certifies one RTL specialization selected by module paths and exported names. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/cmdline racket/list racket/match racket/path racket/string rhombus/parse
         (only-in "../rhodium/frontend/kernel.rhm" run_elaboration)
         (only-in "../rhodium/frontend/foundation.rhm" Bits)
         (only-in "../rhodium/formal/snapshot.rhm" formal_subject_top)
         "runner.rkt")
(provide prove-arguments)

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
    [(regexp #px"^-?[0-9]+$") (string->number text)]
    [(regexp #px"^Bits:([1-9][0-9]*)$" (list _ w)) ((rhombus-expression (group Bits)) (string->number w))]
    [_ (raise-user-error 'rspecl-prove "expected an integer, true, false, or Bits:WIDTH; got ~a" text)]))

#| Prove one concrete configuration. All choice paths are relative to the top; the runner still
   checks the selected implementation's seal against the contract declared by its parent. |#
(define (prove-arguments argv)
  (define spec-file #f)
  (define view #f)
  (define choices (make-hash))
  (command-line
   #:program "rspecl-prove" #:argv argv
   #:once-each
   [("--spec") path "RSPECL file (default: RTL path with .rspl extension)" (set! spec-file path)]
   [("--view") name "Exported spec (default: RTL constructor name)" (set! view name)]
   #:multi
   [("--child") site path name "Implementation spec for a shared child (site or nested/site, file, export)"
    (define occurrence (string-split site "/" #:trim? #f))
    (when (or (null? occurrence) (member "" occurrence) (hash-has-key? choices occurrence))
      (raise-user-error 'rspecl-prove "empty or duplicate child path: ~a" site))
    (hash-set! choices occurrence (dynamic-require (path->complete-path path) (string->symbol name)))]
   #:args (rtl constructor . parameters)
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
   (define top (formal_subject_top (run_elaboration
                 (lambda () (keyword-apply make-circuit kws (map (lambda (k) (hash-ref named k)) kws)
                                           (reverse positional))))))
   (define spec (dynamic-require (path->complete-path (or spec-file (path-replace-extension rtl #".rspl")))
                                 (string->symbol (or view constructor))))
   (prove-design top spec #:implementations choices)
   (printf "Proved ~a against ~a (~a)\n" constructor (or view constructor) (string-join parameters ", "))))

(module+ main (prove-arguments (current-command-line-arguments)))
