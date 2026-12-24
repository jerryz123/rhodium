#lang rosette
;; SPDX-License-Identifier: Apache-2.0

(require rackunit (only-in racket/base [eq? host-eq?])
         "decode-test.rhm" "../spec-engine.rkt" (only-in "../spec.rhm" spec_snapshot)
         "../refinement-terms.rkt" "../transaction-induction.rkt"
         (rename-in "../refinement.rkt" [check-refinement-phase! check-phase]))

(test-case "synthesis freedom survives composition, while substitution preserves concrete output bits"
  (define (check-output word mask [simulate? #f])
    (prove-leaf partially_cared (masked_result word mask) (lambda (_) (hash))
                (lambda (pins inputs state)
                  (values (hash "result" (observation #t (hash-ref pins "result"))) (hash)))
                #:check-rsim? simulate?))
  (call-with-refinement-solver
   (lambda ()
     (check-not-exn (lambda () (check-output 0 6 #t)))
     (check-not-exn (lambda () (check-output 1 6)))
     (check-exn #rx"rsim/result" (lambda () (check-output 1 6 #t)))
     (check-exn exn:fail:counterexample? (lambda () (check-output 2 6)))
     (check-exn exn:fail:counterexample? (lambda () (check-output 0 7 #t)))))
  (define model (spec_snapshot (masked_result 0 6)))
  (define (possible? selector value)
    (define-values (wire ok) (spec-pin-at model "result" (hash) (hash "selector" (bv selector 3))))
    (sat? (solve (assert (&& ok (bveq wire (bv value 3)))))))
  (check-true (possible? 0 0))
  (check-true (possible? 0 1))
  (check-false (possible? 0 2))
  (check-false (possible? 1 1)))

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

(define (project-byte premise claim)
  (define-values (exact candidate) ((make-step-reducer premise) claim #:successor? #t))
  candidate)

#| Preserve enabled bytes in a 128-bit word and zero all other positions. |#
(define (masked data mask)
  (for/fold ([word #f]) ([i (in-range 16)])
    (define lo (* 8 i))
    (define byte (if (bveq (extract i i mask) (bv 1 1))
                     (extract (+ lo 7) lo data) (bv 0 8)))
    (if word (concat byte word) byte)))

(test-case "arbitrary byte follows packed aliases and only active equality guards"
  (define-symbolic* data (bitvector 128))
  (define-symbolic* mask (bitvector 16))
  (define-symbolic* packet (bitvector 144))
  (define-symbolic* valid boolean?)
  (define premise (=> valid (bveq packet (concat data mask))))
  (define agreement
    (bveq (masked data mask) (masked (extract 143 16 packet) (extract 15 0 packet))))
  (define (project term) (project-byte premise term))
  (define claim (=> valid agreement))
  (define reduced (project claim))
  (check-false (host-eq? reduced claim))
  (check-true (unsat? (solve (assert (&& premise (! reduced))))))
  (check-true (sat? (solve (assert (&& premise (! (project agreement)))))))
  (check-eq? (project (! agreement)) (! agreement)))

(test-case "a mixture of two snapshots violates whole-word readback"
  (define-symbolic* data (bitvector 128))
  (define-symbolic* mask (bitvector 16))
  (define read (masked data mask))
  (define claim (|| (bveq read (bv 0 128)) (bveq read data)))
  (define mixed (&& (bveq data (bv -1 128)) (bveq mask (bv 1 16))))
  (define reduced (project-byte mixed claim))
  (check-false (host-eq? reduced claim))
  (check-true (sat? (solve (assert (&& mixed (! reduced)))))))

(test-case "arbitrary byte retries spurious violations and reports exact byte witnesses"
  (define-symbolic* data (bitvector 128))
  (define-symbolic* mask (bitvector 16))
  (define-symbolic* flags boolean? #:length 32)
  (define claim (bveq (masked data mask) (bv 0 128)))
  (define goals (append (map (lambda (f) (cons 'flag f)) flags)
                        (list (cons (successor-part "masked word") claim))))
  ;; The abstract bit does not know that an unsigned mask below one is zero.
  (define none (&& (andmap values flags) (bvult mask (bv 1 16))))
  (check-true (sat? (solve (assert (&& none (! (project-byte none claim)))))))
  (call-with-refinement-solver
   (lambda ()
     (check-not-exn (lambda () (check-phase 'step none goals)))
     (for ([i '(0 7 15)])
       (define bit (arithmetic-shift 1 (* 8 i)))
       (define domain (&& (andmap values flags) (bveq data (bv bit 128))
                          (bveq mask (bv (arithmetic-shift 1 i) 16))))
       (check-exn
        (lambda (e)
          (and (exn:fail:counterexample? e)
               (= bit (hash-ref (exn:fail:counterexample-inputs e) "data"))))
        (lambda () (check-phase 'step domain goals #:inputs (hash "data" data))))))))

(test-case "opaque fields preserve equality patterns across aligned slices and repeated fields"
  (define-symbolic* pair (bitvector 256))
  (define-symbolic* a b (bitvector 128))
  (define words (list a b (extract 255 128 pair) (extract 127 0 pair) (bv 0 128)))
  ;; Four independent inputs and zero need at least five possible values.
  (define different
    (for*/fold ([ok #t]) ([i (in-range 5)] [j (in-range i)])
      (&& ok (! (bveq (list-ref words i) (list-ref words j))))))
  (define compact (opaque-query different))
  (check-false (host-eq? compact different))
  (check-true (sat? (solve (assert compact))))
  (check-true (unsat? (solve (assert (opaque-query (&& different (bveq pair (concat a b)))))))))

(test-case "opaque choices preserve inspected metadata across overlapping projections"
  (define-symbolic* a b (bitvector 192))
  (define-symbolic* packet (bitvector 384))
  (define-symbolic* choose boolean?)
  (define packed (bveq packet (concat a b)))
  (define middle (extract 319 64 packet))
  (define observed (extract 128 127 middle))
  (define boundary (concat (extract 0 0 a) (extract 191 191 b)))
  (define selected (if choose (extract 383 192 packet) (extract 191 0 packet)))
  (define violation
    (&& packed (! (&& (bveq selected (if choose a b)) (bveq observed boundary)))))
  (define compact (opaque-query violation))
  (check-false (host-eq? compact violation))
  (check-true (unsat? (solve (assert compact))))
  (check-true (sat? (solve (assert (opaque-query (&& packed (! (bveq selected (if choose b a)))))))))
  (check-true (sat? (solve (assert (opaque-query (&& packed (! (bveq observed (bv 0 2))))))))))

(test-case "computed payloads stay concrete and violations retain full-width witnesses"
  (define-symbolic* a b (bitvector 128))
  (for ([claim (list (bveq (bvadd a b) a) (bvult a b) (bveq a (bv 3 128))
                     (forall (list a) (bveq a b)))])
    (check-eq? (opaque-query claim) claim))
  (define top-bit (bveq (extract 127 127 a) (bv 1 1)))
  (call-with-refinement-solver
   (lambda ()
     (check-exn
      (lambda (e)
        (and (exn:fail:counterexample? e)
             (>= (hash-ref (exn:fail:counterexample-inputs e) "word") (expt 2 127))))
      (lambda () (check-phase 'step #t (list (cons 'payload (! top-bit))) #:inputs (hash "word" a)))))))

(test-case "both selector polarities must satisfy a split preservation check"
  (define-symbolic* select allowed boolean?)
  (define domain (|| select allowed))
  (call-with-refinement-solver
   (lambda ()
     (define (check-selection claim)
       (check-phase 'preservation domain
                    (list (cons 'enabled domain) (cons 'successor claim))
                    #:split select #:inputs (hash "select" select "allowed" allowed)))
     (check-not-exn (lambda () (check-selection (=> (! select) allowed))))
     (for ([bad '(#t #f)])
       (check-exn
        (lambda (e)
          (and (exn:fail:counterexample? e)
               (equal? (hash-ref (exn:fail:counterexample-inputs e) "select") bad)))
        (lambda () (check-selection (! (equal? select bad)))))))))

(test-case "fixed priority agrees with a circular search starting at zero"
  (for ([n '(1 2 3 8 17 32)])
    (define w (max 1 (integer-length (sub1 n))))
    (define-symbolic* mask (bitvector n))
    (define-symbolic* start (bitvector w))
    (define model
      (hash "state" (hash) "inputs" (hash "mask" (list "bits" n) "start" (list "bits" w))
            "outputs" (hash "out" `(("literal" ("bool") #t)
                                     ("select-circular" ("bits" ,w) #f
                                      ("input" ("bits" ,n) "mask") ("input" ("bits" ,w) "start"))))))
    (define (pick cursor)
      (define-values (index ok)
        (spec-pin-at model "out" (hash) (hash "mask" mask "start" cursor)))
      (check-true ok)
      index)
    (define actual (pick (bv 0 w)))
    (define reference (pick start))
    (check-true (unsat? (solve (assert (&& (bveq start (bv 0 w)) (! (bveq reference actual)))))))))
