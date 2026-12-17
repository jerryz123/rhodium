#lang rosette
;; SPDX-License-Identifier: Apache-2.0
(require (only-in "../rtl-boundary.rhm" interface_prefixes)
         (only-in "../../rhodium/formal/snapshot.rhm" formal_snapshot))

;; Pack named test fields from the actual endpoint layout; never hard-code record bit offsets.
(provide packet-type pack)
(define (packet-type top group [direction "inputs"] [member "bits"])
  (define s (formal_snapshot top))
  (define m (findf (lambda (v) (equal? (hash-ref v "id") (hash-ref s "top"))) (hash-ref s "modules")))
  (define prefixes (interface_prefixes top))
  (for*/first ([p (hash-ref m direction)]
               #:when (equal? (hash-ref prefixes (hash-ref p "name") #f) group)
               [f (hash-ref (hash-ref p "type") "fields")] #:when (equal? (hash-ref f "name") member))
    (hash-ref f "type")))
(define (pack type values)
  (if (hash? values)
      (for/fold ([n 0]) ([f (hash-ref type "fields")])
        (define t (hash-ref f "type"))
        (+ (arithmetic-shift n (hash-ref t "width")) (pack t (hash-ref values (hash-ref f "name") 0))))
      values))
