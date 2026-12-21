#lang rosette
#| Simplifies refinement obligations while preserving a witness for every concrete violation. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/sequence in-slice)
         (only-in rosette/base/core/term term<?)
         (only-in racket/base [equal? host-equal?] [eq? host-eq?])
         (only-in racket/set seteq set-union set-intersect in-set)
         (only-in rosette/base/core/polymorphic ite))
(provide make-step-reducer opaque-query packed-output-claims)

#| Recognize a packed record made entirely of slices of one selected word.
   Identity matters here. Distinct selections may use different guards. |#
(define (projection-source layout)
  (match layout
    [(expression (== extract host-eq?) _ _ base)
     ;; A slice may span several fields of a repacked subrecord.
     (match base
       [(expression (== ite host-eq?) _ _ _) base]
       [_ (projection-source base)])]
    [(expression (== concat host-eq?) high low)
     (define word (projection-source high))
     (and word (host-eq? word (projection-source low)) word)]
    [_ #f]))

#| Distribute the complete projection through the selection tree. Projecting
   each source once exposes the old packed values already used by the relation. |#
(define (project-selection layout source)
  (define memo (make-hasheq))
  #| Preserve the original slice bounds, ordering and concatenation shape. |#
  (define (pack part word)
    (match part
      [(== source host-eq?) word]
      [(expression (== extract host-eq?) hi lo base) (extract hi lo (pack base word))]
      [(expression (== concat host-eq?) high low) (concat (pack high word) (pack low word))]))
  #| Shared branches may occur under different guards. Cache unconditional values only. |#
  (define (project word)
    (hash-ref! memo word
      (lambda ()
        (match word
          [(expression (== ite host-eq?) guard yes no)
           (define left (project yes))
           (define right (project no))
           (if guard left right)]
          [_ (pack layout word)]))))
  (project source))

#| Share rewritten terms within one phase. Follow Boolean obligations and selected
   values, leaving guards, isolated slices and mixed-source records untouched. |#
(define (make-projection-forwarder)
  (define memo (make-hasheq))
  #| Reuse the original term when no packed projection changed below it. |#
  (define (forward term)
    (hash-ref! memo term
      (lambda ()
        (match term
          [(expression (== concat host-eq?) _ _)
           (define source (projection-source term))
           (if source (project-selection term source) term)]
          [(expression (and op (or (== && host-eq?) (== || host-eq?)
                                   (== ! host-eq?) (== bveq host-eq?))) args ...)
           (define next (map forward args))
           (if (andmap host-eq? args next) term (apply op next))]
          [(expression (== ite host-eq?) guard yes no)
           (define left (forward yes))
           (define right (forward no))
           (if (and (host-eq? left yes) (host-eq? right no)) term (if guard left right))]
          [_ term]))))
  forward)

#| Collect equalities implied by the retained premise. Under a disjunction
   only facts common to every alternative survive. Keep the guard of each
   top-level implication as a condition to prove at the use site. |#
(define (guarded-equalities premise)
  (define memo (make-hasheq))
  (define facts (make-hasheq))
  #| Gather positive equalities without descending into negated predicates. |#
  (define (common term)
    (hash-ref! memo term
      (lambda ()
        (match term
          [(expression (== bveq host-eq?) _ _) (seteq term)]
          [(expression (== && host-eq?) args ...) (apply set-union (map common args))]
          [(expression (== || host-eq?) args ...) (apply set-intersect (map common args))]
          [_ (seteq)]))))
  #| Store both orientations so operand ordering has no semantic significance. |#
  (define (record term guard)
    (for ([eq (in-set (common term))])
      (match-define (expression _ a b) eq)
      (hash-update! facts a (lambda (xs) (cons (cons guard b) xs)) '())
      (hash-update! facts b (lambda (xs) (cons (cons guard a) xs)) '())))
  #| A conjunction supplies independent facts. A guarded fact needs its antecedent. |#
  (define (collect term)
    (match term
      [(expression (== && host-eq?) args ...) (for-each collect args)]
      [(expression (== || host-eq?) (expression (== ! host-eq?) g) body) (record body g)]
      [(expression (== || host-eq?) body (expression (== ! host-eq?) g)) (record body g)]
      [_ (record term #t)]))
  (collect premise)
  facts)

#| Recover contiguous payloads split across packing boundaries. Rosette already
   folds extracts within one arm and merges adjacent slices of the same word. |#
(define (payload-slice word)
  (match word
    [(expression (== extract host-eq?) hi lo (expression (== concat host-eq?) high low))
     (define cut (bitvector-size (type-of low)))
     (if (and (< lo cut) (<= cut hi))
         (concat (payload-slice (extract (- hi cut) 0 high))
                 (payload-slice (extract (sub1 cut) lo low)))
         word)]
    [_ word]))

#| Construct a sufficient equality test on the selected sources. A live old
   word may stand for its guarded projection. Incoming records must also
   agree on all metadata above the corresponding payload slices. |#
(define (guarded-agreement facts left right)
  (define used? #f)
  ;; Comparing two choice trees can build a quadratic number of predicates.
  ;; Spend at most one node per compared bit, with room for small control trees.
  (define remaining (max 64 (bitvector-size (type-of left))))
  #| Match a selected slice against the same bits of a premise-equal word. |#
  (define (payload a b)
    (match a
      [(expression (== extract host-eq?) hi lo (expression (== ite host-eq?) c yes no))
       (define target (payload-slice b))
       (for*/fold ([ok #f]) ([arm (list (cons c yes) (cons (! c) no))]
                             [fact (hash-ref facts (cdr arm) '())]
                             #:when (host-eq? (payload-slice (extract hi lo (cdr fact))) target))
         (set! used? #t)
         (|| ok (&& (car arm) (car fact))))]
      [_ #f]))
  #| Only drop a packed suffix when all its bits are covered. |#
  (define (same-source a b)
    (cond
      [(host-eq? a b) #t]
      [else
       (match* (a b)
         [((expression (== concat host-eq?) ah al) (expression (== concat host-eq?) bh bl))
          #:when (host-equal? (type-of al) (type-of bl))
          (define suffix (same-source al bl))
          (if (host-eq? suffix #f) #f (&& (bveq ah bh) suffix))]
         [(_ _) (|| (payload a b) (payload b a))])]))
  #| Follow at most one old-state binding per path, even for cyclic equalities. |#
  (define (choices word visit stop)
    (define memo (make-hasheq))
    #| Memoize each branch independently of the path that selected it. |#
    (define (walk w bind?)
      (define cache (hash-ref! memo bind? make-hasheq))
      (hash-ref! cache w
        (lambda ()
          (when (zero? remaining) (stop #f))
          (set! remaining (sub1 remaining))
          (match w
            [(expression (== ite host-eq?) c yes no)
             (define a (walk yes bind?))
             (define b (walk no bind?))
             (if c a b)]
            [(? constant?) #:when bind?
             (for/fold ([ok (visit w)]) ([fact (hash-ref facts w '())])
               (|| ok (&& (car fact) (walk (cdr fact) #f))))]
            [_ (visit w)]))))
    (walk word #t))
  (let/ec stop
    (define result
      (choices left (lambda (a) (choices right (lambda (b) (same-source a b)) stop)) stop))
    (and used? result)))

#| Rewrite equalities only in positive positions. Guards, negations and other
   operators can reverse polarity or inspect equality as a value. |#
(define (map-positive-equalities claim visit)
  (define memo (make-hasheq))
  #| Visit shared predicates once, preserving untouched Boolean structure. |#
  (define (walk term)
    (hash-ref! memo term
      (lambda ()
        (match term
          [(expression (and op (or (== && host-eq?) (== || host-eq?))) args ...)
           (define next (map walk args))
           (if (andmap host-eq? args next) term (apply op next))]
          [(expression (== bveq host-eq?) a b) (visit term a b)]
          [_ term]))))
  (walk claim))

#| Strengthen positive equalities between selected records. Retry the exact
   forwarded claim if this sufficient condition fails. |#
(define (guarded-claim facts claim)
  (map-positive-equalities claim
    (lambda (term a b)
      (match* (a b)
        [((expression (== ite host-eq?) _ _ _) (expression (== ite host-eq?) _ _ _))
         (define test (guarded-agreement facts a b))
         (if (host-eq? test #f) term test)]
        [(_ _) term]))))

#| Recognize a byte mux at the head of a packed word under input selections.
   This is a cost heuristic. The proof still projects every byte position. |#
(define (masked-word? word)
  (define seen (make-hasheq))
  #| Follow only word choices, skipping their control predicates. |#
  (define (visit v)
    (hash-ref! seen v
      (lambda ()
        (match v
          [(expression (== ite host-eq?) _ a b) (or (visit a) (visit b))]
          [(expression (== concat host-eq?) (and h (expression (== ite host-eq?) _ _ _)) _)
           (= 8 (bitvector-size (type-of h)))]
          [_ #f]))))
  (visit word))

#| Project a positive equality onto one arbitrary byte. A counterexample
   chooses one differing index and assigns every fresh symbol the entry
   at that index in its list. Independent choices only add counterexamples. |#
(define (byte-agreement equalities target skip)
  (match-define (expression _ left right) target)
  (define width (bitvector-size (type-of left)))
  (define count (quotient width 8))
  (define memo (make-hash))
  (define windows (make-hash))
  ;; Bound speculative work on large choice trees and many packed aliases.
  ;; Each group below requires up to 128 extractions.
  (define remaining 512)
  #| Abandon the reduction if constructing and lifting lane lists exceeds the budget. |#
  (define (charge!)
    (when (zero? remaining) (skip target))
    (set! remaining (sub1 remaining)))
  #| Lift common operations pointwise. Unrelated vectors may vary independently. |#
  (define (lift xs)
    (hash-ref! memo xs
      (lambda ()
        (charge!)
        (match xs
          [(list x rest ...) #:when (andmap (lambda (y) (host-equal? x y)) rest) x]
          [(list (expression (== ite host-eq?) guards yes no) ...)
           (define c (lift guards))
           (define a (lift yes))
           (define b (lift no))
           (if c a b)]
          [(list (expression (== bveq host-eq?) a b) ...)
           #:when (andmap (lambda (v) (= 1 (bitvector-size (type-of v)))) a)
           (bveq (lift a) (lift b))]
          [(list (expression (== extract host-eq?) hi lo words) ...)
           #:when (andmap (lambda (v) (host-eq? v (car words))) words)
           (define word (car words))
           (define size (bitvector-size (type-of (car xs))))
           (when (host-equal? lo (range (car lo) (+ (car lo) (* size count)) size))
             (hash-set! windows (cons (car lo) size) #t))
           (match word
             [(expression (== ite host-eq?) guard yes no)
              (define a (lift (map (lambda (h l) (extract h l yes)) hi lo)))
              (define b (lift (map (lambda (h l) (extract h l no)) hi lo)))
              (if guard a b)]
             [_ (constant (gensym 'lane) (type-of (car xs)))])]
          [_ (constant (gensym 'lane) (type-of (car xs)))]))))
  #| Use identical lane numbering for corresponding data and mask bits. |#
  (define (project word offset size)
    (charge!)
    (lift (for/list ([i (in-range count)])
            (define lo (+ offset (* size i)))
            (extract (+ lo (sub1 size)) lo word))))
  #| Equality of whole words implies equality of any selected component. |#
  (define (same a b offset size)
    (bveq (project a offset size) (project b offset size)))
  (define selected (same left right 0 8))
  ;; Project packed aliases at the data and mask offsets observed in the
  ;; goal. Only a true original equality can constrain the arbitrary lane.
  (define ranges (hash-keys windows))
  (define support
    (for/fold ([ok #t]) ([term equalities])
      (match-define (expression _ a b) term)
      (define w (bitvector-size (type-of a)))
      (define extra
        (cond [(= w width) (same a b 0 8)]
              [(= w count) (same a b 0 1)]
              [(> w width)
               (for/fold ([all #t]) ([r ranges] #:when (<= (+ (car r) (* (cdr r) count)) w))
                 (&& all (same a b (car r) (cdr r))))]
              [else #t]))
      (&& ok (=> term extra))))
  (=> support selected))

#| Index the retained premise once per phase. Try just one new masked
   equality per claim. Distinct false disjuncts can differ in different
   lanes, so a single common lane cannot witness both failures. |#
(define (make-byte-checker premise)
  (define old (make-hasheq))
  (define equalities '())
  (map-positive-equalities premise
    (lambda (term a b)
      (hash-set! old term #t)
      (set! equalities (cons term equalities))
      term))
  (define ordered (reverse equalities))
  (lambda (claim)
    (define used? #f)
    (map-positive-equalities claim
      (lambda (term a b)
        (define w (bitvector-size (type-of a)))
        (cond [(and (not used?) (<= 128 w 1024) (zero? (modulo w 8))
                    (not (hash-has-key? old term)) (or (masked-word? a) (masked-word? b)))
               (set! used? #t)
               (let/ec skip (byte-agreement ordered term skip))]
              [else term])))))

#| Share exact projections and premise facts within one step. Return both
   the equivalent claim and the candidate to try first. The checker owns
   all solver calls and must retry the equivalent claim for diagnostics. |#
(define (make-step-reducer premise)
  (define forward (make-projection-forwarder))
  (define facts (delay (guarded-equalities premise)))
  (define check-byte (make-byte-checker premise))
  (lambda (claim #:successor? [successor? #f])
    (define exact (forward claim))
    (define test (if (host-eq? exact claim) exact (guarded-claim (force facts) exact)))
    (values exact (if (and successor? (host-eq? test exact)) (check-byte exact) test))))

#| Partition packed words at every observed slice and concatenation boundary.
   Use the same partition for all terms of a width, so comparisons and choices
   never disagree about which bits belong to an opaque field. |#
(define (opaque-offsets claim)
  (let/ec skip
    (define minimum 64)
    (define seen (make-hasheq))
    (define sources (make-hasheqv))
    (define cuts (make-hasheqv))
    (define links (make-hash))
    #| Only bitvectors have a layout. Small control words keep all their bits. |#
    (define (width v) (if (bv? v) (bitvector-size (type-of v)) 0))
    #| Relate a packed word to the subword starting at offset, counted from the LSB. |#
    (define (link! whole part offset)
      (hash-set! links (list whole part offset) #t))
    #| Reject the entire abstraction if a wide word is computed or inspected
       by any operation other than wiring or equality. Only zero is reserved. |#
    (define (scan v)
      (unless (hash-has-key? seen v)
        (hash-set! seen v #t)
        (define w (width v))
        (when (>= w minimum) (hash-ref! cuts w make-hasheqv))
        (match v
          [(expression op args ...)
           (when (or (host-eq? op forall) (host-eq? op exists)) (skip #f))
           (when (or (>= w minimum) (ormap (lambda (a) (>= (width a) minimum)) args))
             (match v
               [(expression (== extract host-eq?) _ lo base) (link! (width base) w lo)]
               [(expression (== concat host-eq?) high low)
                (link! w (width low) 0)
                (link! w (width high) (width low))]
               [(expression (or (== ite host-eq?) (== bveq host-eq?)) _ ...) (void)]
               [_ (skip #f)]))
           (for-each scan args)]
          [(? constant?) #:when (>= w minimum) (hash-update! sources w add1 0)]
          [_ (when (and (>= w minimum) (not (bveq v (bv 0 w)))) (skip #f))])))
    (scan claim)
    (when (hash-empty? sources) (skip #f))
    ;; Propagate in both directions. A field observed through a subrecord
    ;; must keep the same boundaries when the whole record is compared.
    (define edges (make-hasheqv))
    (for ([link (in-hash-keys links)])
      (match-define (list whole part offset) link)
      (when (>= part minimum)
        (hash-update! edges whole (lambda (xs) (cons (cons part (- offset)) xs)) '())
        (hash-update! edges part (lambda (xs) (cons (cons whole offset) xs)) '())))
    #| Bound analysis on overlapping slices that would split a word into individual bits. |#
    (define (mark! w i)
      (define points (hash-ref cuts w))
      (when (and (<= 0 i w) (not (hash-has-key? points i)))
        (when (>= (hash-count points) 256) (skip #f))
        (hash-set! points i #t)
        (for ([edge (hash-ref edges w '())])
          (mark! (car edge) (+ i (cdr edge))))))
    (for ([w (in-hash-keys cuts)])
      (mark! w 0)
      (mark! w w))
    (for ([link (in-hash-keys links)])
      (match-define (list whole part offset) link)
      (mark! whole offset)
      (mark! whole (+ offset part)))
    ;; For each field length an assignment uses at most one value per
    ;; independent source field plus zero. An injective numbering preserves
    ;; equality and disequality, including between different packed layouts.
    (define counts (make-hasheqv))
    (define layouts
      (for/hasheqv ([(w points) cuts])
        (define ordered (sort (hash-keys points) <))
        (for ([lo ordered] [hi (cdr ordered)])
          (hash-update! counts (- hi lo) (lambda (n) (+ n (hash-ref sources w 0))) 0))
        (values w ordered)))
    (define offsets (make-hasheqv))
    (for ([(w ordered) layouts])
      (define mapping (make-hasheqv))
      (hash-set! mapping 0 0)
      (for ([lo ordered] [hi (cdr ordered)])
        (define n (- hi lo))
        (define bits (if (< n minimum) n (max 1 (integer-length (hash-ref counts n)))))
        (hash-set! mapping hi (+ (hash-ref mapping lo) bits)))
      (when (< (hash-ref mapping w) w) (hash-set! offsets w mapping)))
    (and (not (hash-empty? offsets)) offsets)))

#| Rebuild a self-contained formula with query-local IDs. A fresh packed
   input retains the concrete fields alongside the shortened opaque ones. |#
(define (opaque-query claim)
  (define offsets (opaque-offsets claim))
  (define memo (make-hasheq))
  #| Preserve sharing and operator order. Only slices need new indices. |#
  (define (rewrite v)
    (hash-ref! memo v
      (lambda ()
        (match v
          [(expression (== extract host-eq?) hi lo base)
           (define m (hash-ref offsets (bitvector-size (type-of base)) #f))
           (if m (extract (sub1 (hash-ref m (add1 hi))) (hash-ref m lo) (rewrite base))
               (extract hi lo (rewrite base)))]
          [(expression op args ...)
           (define next (map rewrite args))
           (if (andmap host-eq? args next) v (apply expression op next))]
          [(? bv?)
           (define w (bitvector-size (type-of v)))
           (define m (hash-ref offsets w #f))
           (cond [(not m) v]
                 [(constant? v) (constant (gensym 'opaque) (bitvector (hash-ref m w)))]
                 [else (bv 0 (hash-ref m w))])]
          [_ v]))))
  (if offsets (rewrite claim) claim))

#| Rebuild a formula once, respecting any substitutions already proved for
   this phase. Memoized entries stay valid if later substitutions are added. |#
(define (make-rewriter memo)
  #| Preserve DAG sharing even when a replacement occurs under several parents. |#
  (define (rewrite v)
    (hash-ref! memo v
      (lambda ()
        (match v
          [(expression op args ...)
           (define next (map rewrite args))
           (if (andmap host-eq? args next) v (apply expression op next))]
          [_ v]))))
  rewrite)

#| Recognize an unconditional, wide output equality made entirely of
   Boolean predictions and corresponding physical packed selections. |#
(define (output-pairs goal)
  (match goal
    [(expression (== bveq host-eq?) a b)
     (define width (bitvector-size (type-of a)))
     (and (>= width 32)
          (let/ec skip
            (for/list ([i (in-range width)])
              (match (list (extract i i a) (extract i i b))
                [(or (list (expression (== ite host-eq?) p (== (bv 1 1) host-equal?) (== (bv 0 1) host-equal?))
                           (and bit (expression (== extract host-eq?) _ _ _)))
                     (list (and bit (expression (== extract host-eq?) _ _ _))
                           (expression (== ite host-eq?) p (== (bv 1 1) host-equal?) (== (bv 0 1) host-equal?))))
                 (cons p bit)]
                [_ (skip #f)]))))]
    [_ #f]))

#| Check cascaded decisions in dependency order. Each comparison uses only
   earlier cuts. If it holds for arbitrary common bits, it holds when those
   bits are the actual earlier results. After all comparisons, check the rest
   of the phase with each physical selection's definition still intact and
   its predecessors abstracted. A concrete failure witnesses either the
   first differing bit or a remaining obligation. |#
(define (packed-output-claims goals)
  (define physical (assq 'physical-pins goals))
  (define pairs (and physical (output-pairs (cdr physical))))
  (and pairs
       (let ()
         (define cuts (make-hasheq))
         (define abstract (make-rewriter cuts))
         (define selections (make-hasheq))
         (define claims
           (for/list ([pair (sort pairs term<? #:key car)])
             (define pred (car pair))
             (define bit (cdr pair))
             (match-define (expression _ _ _ source) bit)
             (define actual (bveq (abstract bit) (bv 1 1)))
             (define claim (equal? (abstract pred) actual))
             (define-symbolic* common boolean?)
             (hash-set! selections source (abstract source))
             (hash-set! selections pred actual)
             (hash-set! cuts pred common)
             (hash-set! cuts bit (if common (bv 1 1) (bv 0 1)))
             claim))
         ;; Every bit of this equality is checked above, including any
         ;; duplicate observation of the same physical pins.
         (hash-set! selections (cdr physical) #t)
         (define rewrite (make-rewriter selections))
         (append (for/list ([batch (in-slice 16 claims)]) (andmap values batch))
                 (list (andmap (lambda (g) (rewrite (cdr g))) goals))))))
