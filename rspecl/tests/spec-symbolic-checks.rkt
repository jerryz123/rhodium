#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit racket/match "../../rhodium/formal/spec-engine.rkt")
(provide check_fifo check_guard check_concat check_membership check_any check_subtraction check_vec)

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

;; Match only the count and live prefix; unused symbolic cells may contain arbitrary bits.
(define (matches-queue? q words)
  (define n (sequence-value-count q))
  (&& (bveq n (bv (length words) (type-of n)))
      (for/fold ([ok #t]) ([value (sequence-value-slots q)] [expected words])
        (&& ok (bveq value (bv expected 2))))))

(define (matches-view? fields expected)
  (&& (for/and ([name (hash-keys expected)]) (hash-has-key? fields name))
      (for/fold ([ok #t]) ([(name field) fields])
        (&& ok
            (if (hash-has-key? expected name)
                (let ([v (hash-ref expected name)])
                  (&& (observation-care field)
                      (equal? (observation-value field) (if (boolean? v) v (bv v 2)))))
                (! (observation-care field)))))))

(define (check_fifo snapshot concrete-row)
  (define e (symbolic-spec-edge snapshot))
  (define q (hash-ref (edge-state e) "q"))
  (define next (hash-ref (edge-next e) "q"))
  (define in (edge-inputs e))
  (define words (range 4))
  (define queues (append '(()) (map list words) (for*/list ([a words] [b words]) (list a b))))
  (define cases 0)
  (define-values (covered mismatch)
    (for*/fold ([covered #f] [mismatch #f])
               ([old queues] [reset '(#f #t)] [offer '(#f #t)] [consume '(#f #t)] [word words])
      (set! cases (add1 cases))
      (define row (&& (matches-queue? q old) (equal? (hash-ref in "reset") reset)
                      (equal? (hash-ref in "ingress.valid") offer) (equal? (hash-ref in "egress.ready") consume)
                      (bveq (hash-ref in "ingress.bits") (bv word 2))))
      ;; Exhibit a witness per row: a generator that aliases two inputs must not
      ;; get a vacuous agreement result for combinations it can no longer represent.
      (define binding (hash (sequence-value-count q) (bv (length old) 2)
                            (hash-ref in "reset") reset (hash-ref in "ingress.valid") offer
                            (hash-ref in "egress.ready") consume (hash-ref in "ingress.bits") (bv word 2)))
      (define witness (sat (for/fold ([h binding]) ([slot (sequence-value-slots q)] [v old])
                             (hash-set h slot (bv v 2)))))
      (check-true (evaluate (&& row (edge-legal e)) witness))
      (match-define (list outputs events after) (concrete-row old reset offer consume word))
      (define agrees (&& (matches-view? (edge-outputs e) outputs) (matches-view? (edge-events e) events)
                         (matches-queue? next after)))
      (values (|| covered row) (|| mismatch (&& row (! agrees))))))
  (check-equal? cases 672)
  (check-true (sat? (solve (assert (edge-legal e)))))
  ;; No encodings outside the 672 rows are legal, nor are any row encodings excluded.
  (check-true (unsat? (solve (assert (! (equal? covered (edge-legal e)))))))
  (check-true (unsat? (solve (assert (&& (edge-legal e) (! (edge-defined e)))))))
  (check-true (unsat? (solve (assert mismatch)))))

(define (check_guard snapshot)
  (define e (symbolic-spec-edge snapshot))
  (define gate (hash-ref (edge-inputs e) "gate"))
  (check-true (sat? (solve (assert (&& (edge-legal e) (! (edge-defined e)))))))
  (check-true (unsat? (solve (assert (&& (edge-legal e) (! (equal? (edge-defined e) (! gate)))))))))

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
