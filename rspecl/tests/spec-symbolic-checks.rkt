#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit racket/match "../../rhodium/formal/spec-engine.rkt")
(provide check_fold check_selection check_guard check_short_circuit check_sharing check_concat check_membership check_any check_subtraction check_vec)

;; The spare selector must be reachable, not removed from the solver's input domain.
(define (check_vec snapshot total?)
  (define e (symbolic-spec-edge snapshot))
  (define i (hash-ref (edge-inputs e) "i"))
  (define care (hash-ref (edge-inputs e) "care"))
  (define packed (hash-ref (edge-inputs e) "lanes"))
  (define invalid (bveq i (bv 3 2)))
  (define witness (solve (assert (&& care (edge-legal e) (! (edge-defined e))))))
  (if total?
      (check-true (unsat? witness))
      (begin (check-true (sat? witness)) (check-equal? (evaluate i witness) (bv 3 2))))
  (define out (hash-ref (edge-outputs e) "read"))
  (define expected (cond [(bveq i (bv 0 2)) (extract 7 0 packed)]
                         [(bveq i (bv 1 2)) (extract 15 8 packed)]
                         [(bveq i (bv 2 2)) (extract 23 16 packed)]
                         [else (bv #x55 8)]))
  (define ok (&& (edge-legal e) (equal? (observation-care out) care)
                 (equal? (edge-defined e) (|| total? (! care) (! invalid)))
                 (=> (&& care (edge-defined e)) (bveq (observation-value out) expected))))
  (check-true (unsat? (solve (assert (! ok))))))

;; Check the lane-by-lane interpreter against a packed, lowest-set-bit oracle.
(define (check_selection snapshot width)
  (define e (symbolic-spec-edge snapshot))
  (define requests (hash-ref (edge-inputs e) "requests"))
  (define start (hash-ref (edge-inputs e) "start"))
  (define address (hash-ref (edge-inputs e) "address"))
  (define (out k) (observation-value (hash-ref (edge-outputs e) k)))
  (define suffix (bvand requests (bvshl (bv -1 width) (zero-extend start (bitvector width)))))
  (define eligible (if (bvzero? suffix) requests suffix))
  (define grant (bvand eligible (bvneg eligible)))
  (define decoded (bvshl (bv 1 width) (zero-extend (out "index") (bitvector width))))
  (define addressed (bvlshr (zero-extend requests (bitvector 66)) address))
  (define ok (&& (edge-defined e)
                 (bveq (out "grant") grant)
                 (equal? (out "valid") (! (bvzero? requests)))
                 (if (bvzero? requests) (bvzero? (out "index")) (bveq decoded grant))
                 (equal? (out "member") (bveq (extract 0 0 addressed) (bv 1 1)))))
  (check-true (unsat? (solve (assert (! ok))))))

;; Invert subtraction with addition (independent of the opcode under test), and check
;; the old decrement tree, including its concrete wrapped result when x is zero.
(define (check_subtraction snapshot width)
  (define e (symbolic-spec-edge snapshot))
  (define x (hash-ref (edge-inputs e) "x"))
  (define y (hash-ref (edge-inputs e) "y"))
  (define (out k) (observation-value (hash-ref (edge-outputs e) k)))
  (define ok (&& (edge-defined e)
                 (bveq (bvadd (out "difference") y) x)
                 (bveq (out "new") (out "old"))
                 (=> (bvzero? x) (bveq (out "new") (bv -1 width)))))
  (check-true (unsat? (solve (assert (! ok))))))

;; For every legal split of asymmetric banks, unconstrained padding must never precede a live word.
(define (check_concat snapshot)
  (define e (symbolic-spec-edge snapshot))
  (define older (hash-ref (edge-inputs e) "older"))
  (define younger (hash-ref (edge-inputs e) "younger"))
  (define actual (observation-value (hash-ref (edge-outputs e) "joined")))
  (for* ([n (in-range 3)] [m (in-range 2)])
    (define row (&& (bveq (sequence-value-count older) (bv n 2))
                    (bveq (sequence-value-count younger) (bv m 1))))
    (define words (append (take (sequence-value-slots older) n) (take (sequence-value-slots younger) m)))
    (define ok (&& (edge-defined e) (= (bitvector->natural (sequence-value-count actual)) (+ n m))
                   (equal? (take (sequence-value-slots actual) (+ n m)) words)))
    (check-true (unsat? (solve (assert (&& row (! ok))))))))

;; Sequence results are freshly allocated on evaluation. Identity here checks
;; that the same computation served both observations and the state update.
(define (check_sharing snapshot)
  (define initial (spec-initial-state snapshot))
  (define (push state bit) (spec-edge-at snapshot state (hash "gate" bit)))
  (define first (push initial #t))
  (define next (hash-ref (edge-next first) "q"))
  (check-true (edge-defined first))
  (check-eq? next (observation-value (hash-ref (edge-outputs first) "preview")))
  (check-eq? next (observation-value (hash-ref (edge-events first) "sent")))
  (check-equal? (sequence-value-slots next) '(#t))
  (define other (push initial #f))
  (check-equal? (sequence-value-slots (hash-ref (edge-next other) "q")) '(#f))
  ;; Neither observation cares, but the same append is demanded by the update.
  (check-false (edge-defined (push (edge-next first) #f))))

(define (check_guard snapshot)
  (define e (symbolic-spec-edge snapshot))
  (define gate (hash-ref (edge-inputs e) "gate"))
  (for ([enabled? '(#f #t)])
    (define concrete-edge
      (spec-edge-at snapshot (spec-initial-state snapshot)
                    (hash-set (edge-inputs e) "gate" enabled?)))
    (check-equal? (edge-defined concrete-edge) (not enabled?)))
  (check-true (sat? (solve (assert (&& (edge-legal e) (! (edge-defined e)))))))
  (check-true (unsat? (solve (assert (&& (edge-legal e) (! (equal? (edge-defined e) (! gate)))))))))

;; Only the gate is available. Reading the inactive pin would fail its lookup.
(define (check_short_circuit snapshot)
  (define (offer port gate)
    (define-values (value ok) (spec-pin-at snapshot port (hash) (hash "gate" gate)))
    (list value ok))
  (check-equal? (offer "and" #f) '(#f #t))
  (check-equal? (offer "yes" #t) '(#t #t))
  (check-equal? (offer "no" #f) '(#t #t))
  ;; Even when its payload is concrete, an undefined decision must fail the edge.
  (check-false (second (offer "bad_and" #f)))
  (check-false (second (offer "bad_if" #f))))

;; Exhaust the legal counts of a two-slot word sequence with independent, arbitrary slots.
(define (check_membership snapshot)
  (define e (symbolic-spec-edge snapshot))
  (match-define (sequence-value n (list a b)) (hash-ref (edge-state e) "q"))
  (define needle (hash-ref (edge-inputs e) "word"))
  (define expected (cond [(bveq n (bv 0 2)) #f]
                         [(bveq n (bv 1 2)) (bveq a needle)]
                         [else (|| (bveq a needle) (bveq b needle))]))
  (define found (observation-value (hash-ref (edge-outputs e) "found")))
  (check-true (unsat? (solve (assert (&& (edge-legal e)
                                         (! (&& (edge-defined e) (equal? found expected)))))))))

;; Independently describe which of two slots is demanded. The first match
;; suppresses a bad second word, while a bad first word fails even if the second matches.
(define (check_any snapshot)
  (define e (symbolic-spec-edge snapshot))
  (match-define (sequence-value n (list a b)) (hash-ref (edge-state e) "q"))
  (define needle (hash-ref (edge-inputs e) "word"))
  (define first-live (! (bveq n (bv 0 2))))
  (define visit-second (&& (bveq n (bv 2 2)) (! (bveq a needle))))
  (define defined (&& (=> first-live (! (bveq a (bv 7 3))))
                      (=> visit-second (! (bveq b (bv 7 3))))))
  (define expected (|| (&& first-live (bveq a needle)) (&& visit-second (bveq b needle))))
  (define found (observation-value (hash-ref (edge-outputs e) "found")))
  (check-true (unsat? (solve (assert (&& (edge-legal e)
                                         (|| (! (equal? (edge-defined e) defined))
                                             (&& defined (! (equal? found expected))))))))))

(define (check_fold snapshot)
  (define e (symbolic-spec-edge snapshot))
  (define rows (hash-ref (edge-inputs e) "rows"))
  (define mask (hash-ref (edge-inputs e) "active"))
  (define (out name) (observation-value (hash-ref (edge-outputs e) name)))
  (define (live i) (bveq (extract i i mask) (bv 1 1)))
  (define (column i) (concat (extract (+ 3 i) (+ 3 i) rows) (extract i i rows)))
  (define (edited i) (if (live i) (column i) (bv 1 2)))
  (define shifted (if (live 0) (bv 4 6) (bv 1 6)))
  (define final (if (live 2) (concat (extract 3 0 shifted) (bv 2 2)) shifted))
  (define ok (&& (edge-legal e) (equal? (edge-defined e) (! (live 1)))
                 (bveq (out "columns") (concat (column 2) (column 1) (column 0)))
                 (bveq (out "edited") (concat (edited 2) (edited 1) (edited 0)))
                 (=> (edge-defined e) (bveq (out "value") final))))
  (check-true (unsat? (solve (assert (! ok))))))
