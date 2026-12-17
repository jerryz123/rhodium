#lang racket/base
#| Executes configuration matrices and checks every discovered goal against a reviewed coverage floor. |#
;; SPDX-License-Identifier: Apache-2.0
(require json racket/list racket/string "discovery.rkt")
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

#| Explicit goals select root exports, including alternative views and non-adjacent specs.
   Without goals the case retains exhaustive hierarchy discovery. |#
(define (selection c)
  (define goals (hash-ref c 'goals #f))
  (define children (hash-ref c 'children (hasheq)))
  (when (and (not goals) (not (hash-empty? children)))
    (error 'check "child choices require explicit root goals"))
  (define (reference name)
    (unless (string? name) (error 'check "expected file.rspl:export"))
    (or (regexp-match #px"^([^:]+[.]rspl):([^:]+)$" name)
        (error 'check "expected file.rspl:export, got ~a" name)))
  (if goals
      (begin
        (unless (and (list? goals) (pair? goals) (not (check-duplicates goals)))
          (error 'check "expected unique, nonempty root goals"))
        (append
         (append-map (lambda (goal) (cons "--goal" (cdr (reference goal)))) goals)
         (append* (for/list ([(site choice) children])
                    (list* "--child" (symbol->string site) (cdr (reference choice)))))))
      '()))

#| Verify every case in one process, with fresh elaboration and a fresh proof cache per configuration. |#
(define (run-matrix file selected check)
  (define suite (call-with-input-file file read-json))
  (define cases (hash-ref suite 'cases))
  (define ids (map (lambda (c) (hash-ref c 'id)) cases))
  (when (or (null? cases) (check-duplicates ids) (and selected (not (member selected ids))))
    (error 'check "empty, duplicate, or unknown suite case: ~a" selected))
  (for*/list ([c cases] #:when (or (not selected) (equal? selected (hash-ref c 'id)))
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
