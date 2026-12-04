#lang rosette
;; Check ordinal grant-to-record readback on the joint trace using only a parent seal.
;; SPDX-License-Identifier: Apache-2.0

(require (only-in "composition-binding.rhm" logged_rob)
         rackunit "composition-checks.rkt" "ordered-retirement-observer.rkt"
         (only-in "../../../examples/formal/logged-two-tag-rob.rspl" LoggedTwoTagROB)
         (only-in "../../../rspecl/proof.rkt" event-present event-data event-value fresh-transaction-events transaction-step)
         (only-in "../../../rspecl/rtl-boundary.rhm" transaction_parts)
         (only-in "../spec.rhm" spec_snapshot)
         (only-in "../spec-engine.rkt" symbolic-spec-state spec-initial-state))

(define view (LoggedTwoTagROB logged_rob #:transaction_view #t))
(define-values (_ monitor _i _o) (transaction_parts view))
(define model (spec_snapshot monitor))

;; This theorem has one argument: evidence for the public parent contract.
(define (check-readback evidence)
  (define old (symbolic-spec-state model))
  (define events (fresh-transaction-events view))
  (define-values (ok after) (transaction-step evidence view old events))
  (define-values (kth tag data)
    (check-ordinal-edge old events ok after))
  (define readback (fresh-transaction-events view))
  (define-values (ok2 _next) (transaction-step evidence view after readback))
  (define read? (&& kth ok2 (! (event-present (hash-ref readback "reset")))))
  ;; An immediately following retirement can replace the record only *after* this sample.
  (for* ([t '(#f #t)] [another '(#f #t)])
    (require-feasible (&& read? (equal? tag t) (equal? another (event-present (hash-ref readback "retired"))))))
  (discharge 'kth-grant-readback read?
             (&& (event-present (hash-ref readback "record")) (equal? (event-data (hash-ref readback "record")) tag)
                 (bveq (event-data (hash-ref readback "record_data")) data))))

(module+ test
  (require (only-in "logged-refinement.rkt" verified-logged-transactions verified-renamed-transactions))
  (test-case "the same public theorem holds for both implementations"
    (for ([evidence (list verified-logged-transactions verified-renamed-transactions)])
      (check-readback evidence)))
  (test-case "a completed head may idle indefinitely or retire on the same parent contract"
    (define (take old sample)
      (define-values (ok after) (transaction-step verified-logged-transactions view old sample))
      (check-true ok)
      after)
    (define empty (take (spec-initial-state model) (hash "reset" (event-value #t #t))))
    (define live (take empty (hash "issued" (event-value #t #t) "issued_gen" (event-value #t #f))))
    (define done (take live (hash "echo_b" (event-value #t #f) "data_b" (event-value #t (bv 3 2)))))
    (check-equal? (take done (hash)) done)
    (define logged (take done (hash "retired" (event-value #t #t) "retired_value" (event-value #t (bv 3 2)))))
    (check-true (hash-ref logged "occupied"))
    (check-equal? (hash-ref logged "data") (bv 3 2))))
