#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit (only-in racket/base [eq? host-eq?])
         "../refinement-terms.rkt" "../transaction-induction.rkt"
         (rename-in "../refinement.rkt" [check-refinement-phase! check-phase]))

(test-case "packed projections commute with nested choices and preserve live-slot comparisons"
  (define-symbolic* a b c (bitvector 16))
  (define-symbolic* select shift live boolean?)
  (define-symbolic* expected (bitvector 7))
  #| Reorder nonadjacent fields so shifting or dropping a slice changes the result. |#
  (define (fields word)
    (define pair (concat (extract 4 2 word) (extract 14 14 word)))
    (concat (extract 2 0 pair) (extract 9 6 word)))
  (define word (if select a (if shift b c)))
  (define reduce (make-step-reducer #t))
  (define (forward term)
    (define-values (exact candidate) (reduce term))
    exact)
  (define projected (fields word))
  (check-eq? (forward projected) (if select (fields a) (if shift (fields b) (fields c))))
  (define claim (=> live (bveq expected (if shift projected (fields c)))))
  (define rewritten (forward claim))
  (check-false (host-eq? rewritten claim))
  (check-true (unsat? (solve (assert (! (equal? claim rewritten))))))
  (check-true (sat? (solve (assert (! rewritten)))))
  (define mixed (concat (extract 3 2 word) (extract 9 6 (if shift a c))))
  (check-eq? (forward mixed) mixed))

(test-case "guarded payload agreement requires the transfer, live slot and matching metadata"
  (define-symbolic* pin incoming idle queued (bitvector 12))
  (define-symbolic* old (bitvector 9))
  (define-symbolic* tag (bitvector 1))
  (define-symbolic* load valid transfer live route boolean?)
  #| Omit two bits between the stored tag and the payload. |#
  (define (record w) (concat (extract 10 10 w) (extract 7 0 w)))
  (define data (extract 7 0 (if valid pin idle)))
  (define claim (bveq (record (if load incoming queued)) (if load (concat tag data) old)))
  (define pins (bveq pin incoming))
  (define premise (&& (=> transfer pins) (=> live (bveq old (record queued)))))
  (define reduce (make-step-reducer premise))
  (define-values (exact test) (reduce claim))
  (define matches (bveq tag (extract 10 10 incoming)))
  (check-false (host-eq? test exact))
  (check-true (unsat? (solve (assert (&& premise test (! claim))))))
  (check-true (unsat? (solve (assert (&& premise (if load (&& valid transfer matches) live) (! test))))))
  (define-values (negative retained) (reduce (! claim)))
  (check-eq? negative retained)
  ;; A fact from just one route cannot establish agreement on both routes.
  (define partial (make-step-reducer (=> transfer (|| pins route))))
  (define-values (plain checked) (partial claim))
  (check-eq? checked plain)
  ;; Even when the transfer guarantee is inactive, two sources can coincide.
  ;; The exact retry must prove this case and still reject an incorrect tag.
  (define coincident (&& premise load valid (bveq (extract 7 0 pin) (extract 7 0 incoming))))
  (check-true (sat? (solve (assert (&& coincident matches (! test))))))
  (define-symbolic* flags boolean? #:length 32)
  (define goals (append (map (lambda (f) (cons 'flag f)) flags)
                        (list (cons (successor-part "field payload") claim))))
  (call-with-refinement-solver
   (lambda ()
     (define domain (&& coincident (andmap values flags)))
     (check-not-exn (lambda () (check-phase 'step (&& domain matches) goals)))
     (check-exn #rx"field payload" (lambda () (check-phase 'step (&& domain (! matches)) goals))))))
