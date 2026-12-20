#lang rosette
#| Simplifies refinement obligations while preserving a witness for every concrete violation. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [equal? host-equal?] [eq? host-eq?])
         (only-in racket/set seteq set-union set-intersect in-set)
         (only-in rosette/base/core/polymorphic ite))
(provide make-step-reducer)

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

#| Share exact projections and premise facts within one step. Return both
   the equivalent claim and the candidate to try first. The checker owns
   all solver calls and must retry the equivalent claim for diagnostics. |#
(define (make-step-reducer premise)
  (define forward (make-projection-forwarder))
  (define facts (delay (guarded-equalities premise)))
  (lambda (claim)
    (define exact (forward claim))
    (define test (if (host-eq? exact claim) exact (guarded-claim (force facts) exact)))
    (values exact test)))
