#lang rosette
#| Interprets checked spec snapshots as symbolic one-edge functions with explicit domain obligations. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [equal? host-equal?]))
(provide fresh-event-sample checked-event-sample monitor-event-inputs
         symbolic-spec-edge symbolic-spec-state spec-initial-state fresh-fields spec-state-legal? spec-edge-at spec-pin-at wired-edge-at
         spec-input-assumptions wired-sample-at watched-address observation-matches?
         (struct-out edge) (struct-out sequence-value) (struct-out observation))

;; Only the prefix of slots below count denotes a value; unused slots are unconstrained.
(struct sequence-value (count slots) #:transparent)
(struct observation (care value) #:transparent)
(struct masked-observation observation (mask) #:transparent)

#| A packed output promises exactly the bits selected by its mask. Whole-pin
   care is checked independently, including when no payload bits are promised. |#
(define (observation-matches? expected actual)
  (define value (observation-value expected))
  (if (masked-observation? expected)
      (let ([mask (masked-observation-mask expected)])
        (bveq (bvand mask value) (bvand mask actual)))
      (equal? value actual)))
(struct result (value defined) #:transparent)
(struct edge (state inputs legal outputs events next defined) #:transparent)

;; Keep this ghost distinct from every sampled pin, register, and choice variable.
(define watch-key (gensym 'watched-address))

#| A free constant is universal in the validity check. Fold unused encodings to zero
   rather than adding a premise; every real address still has a representative. |#
(define (watched-address depth)
  (define width (max 1 (integer-length (sub1 depth))))
  (define index (constant (cons watch-key depth) (bitvector width)))
  (if (bvule index (bv (sub1 depth) width)) index (bv 0 width)))

#| Construct a fresh symbolic scalar, or a fixed bank of cells and a finite occupation count. |#
(define (fresh type)
  (match type
    [(list "bool") (define-symbolic* b boolean?) b]
    [(list "bits" width) (define-symbolic* x (bitvector width)) x]
    [(list "seq" cap element)
     (sequence-value (fresh (list "bits" (integer-length cap)))
                     (for/list ([i (in-range cap)]) (fresh element)))]))

#| Convert a host natural to the width of a bounded sequence's count. |#
(define (count-bv n q) (bv n (type-of (sequence-value-count q))))

#| Reject only invalid count encodings, never constrain inactive payload slots. |#
(define (legal-value? v)
  (or (not (sequence-value? v))
      (bvule (sequence-value-count v) (count-bv (length (sequence-value-slots v)) v))))

#| Test only the representation of an old or next state, without assuming anything about wired inputs. |#
(define (spec-state-legal? state) (andmap legal-value? (hash-values state)))

#| Encode a checked literal; zero padding has no observable meaning. |#
(define (literal type data)
  (match type
    [(list "bool") data]
    [(list "bits" width) (bv data width)]
    [(list "seq" cap element)
     (sequence-value (bv (length data) (integer-length cap))
                     (for/list ([i (in-range cap)])
                       (literal element (if (< i (length data)) (list-ref data i)
                                            (if (equal? element '("bool")) #f 0)))))]))

#| Snapshot nodes are immutable and shared by identity. Keep the cache local to
   these bindings so a different edge, pin offer or choice gets fresh results. |#
(define (make-evaluator state inputs [bindings (hasheq)])
  (define cache (make-hasheq))
  #| Memoize the value and its definedness together, only when demanded. |#
  (define (run expr)
    (hash-ref! cache expr (lambda () (interpret expr run state inputs bindings))))
  run)

#| Bit zero of row zero stays at the low end during both permutations.
   Keep each Boolean visible to the packed output equivalence checker. |#
(define (transpose-word word rows)
  (define cols (quotient (bitvector-size (type-of word)) rows))
  (apply concat
         (for*/list ([j (in-range (sub1 cols) -1 -1)] [i (in-range (sub1 rows) -1 -1)])
           (define k (+ (* i cols) j))
           (extract k k word))))

#| A checked lane replacement preserves both fragments outside the new cell. |#
(define (replace-cell word count index cell)
  (define width (bitvector-size (type-of word)))
  (define stride (quotient width count))
  (define bits (if (boolean? cell) (if cell (bv 1 1) (bv 0 1)) cell))
  #| Unrolled fold indices need no symbolic address decoder. |#
  (define (replace i)
    (define offset (* i stride))
    (define end (+ offset stride))
    (define low (if (zero? offset) bits (concat bits (extract (sub1 offset) 0 word))))
    (if (= end width) low (concat (extract (sub1 width) end word) low)))
  (if (concrete? index)
      (if (< (bitvector->natural index) count) (replace (bitvector->natural index)) word)
      ;; Decode each lane once. Selecting full-width copies here expands
      ;; a single indexed write into a quadratic number of bit selections.
      (apply concat
             (for/list ([i (in-range (sub1 count) -1 -1)])
               (define offset (* i stride))
               (if (bveq index (bv i (type-of index))) bits
                   (extract (sub1 (+ offset stride)) offset word))))))

#| Preserve shared contributions when a guarded update both accumulates
   a mask and writes it to a vector. A skipped OR contributes zero, and
   a skipped cell replacement preserves exactly the original cell. |#
(define (fold-merge live old body run)
  (define next (result-value (run body)))
  #| Child values come from this iteration’s cache, including their original guards. |#
  (define (value expr) (result-value (run expr)))
  #| Use the same packed predicates for all consumers of one guarded contribution. |#
  (define (gated word)
    (apply concat
           (for/list ([i (in-range (sub1 (bitvector-size (type-of word))) -1 -1)])
             (if (&& live (bveq (extract i i word) (bv 1 1))) (bv 1 1) (bv 0 1)))))
  (match body
    [(list "bits-concat" (list _ width) _ high low)
     (define cut (second (second low)))
     (concat (fold-merge live (extract (sub1 width) cut old) high run)
             (fold-merge live (extract (sub1 cut) 0 old) low run))]
    [(list "bits-or" _ _ left right) #:when (host-equal? (value left) old)
     (bvor old (gated (value right)))]
    [(list "vec-update" (list _ width) count vec addr cell)
     #:when (and (host-equal? (value vec) old) (concrete? (value addr)) (bv? (value cell)))
     (define stride (quotient width count))
     (define start (* stride (bitvector->natural (value addr))))
     (cond
       [(>= start width) old]
       [else
        (define prior (extract (sub1 (+ start stride)) start old))
        (define item (if (host-equal? prior (bv 0 stride)) (gated (value cell))
                         (if live (value cell) prior)))
        (replace-cell old count (value addr) item)])]
    [_ (if live next old)]))

#| Each active step has its own memo table and immutable lexical bindings.
   An inactive step contributes neither a value change nor a domain obligation. |#
(define (ordered-fold mask initial key body state inputs bindings)
  (define lanes (result-value mask))
  (define width (bitvector-size (type-of lanes)))
  (for/fold ([acc (result (result-value initial) (&& (result-defined mask) (result-defined initial)))])
            ([i (in-range width)])
    (define live (bveq (extract i i lanes) (bv 1 1)))
    (cond
      [(and (concrete? live) (not live)) acc]
      [else
       (define index (bv i (max 1 (integer-length (sub1 width)))))
       (define local (hash-set bindings key (cons (result-value acc) index)))
       (define run (make-evaluator state inputs local))
       (define step (run body))
       (result (fold-merge live (result-value acc) body run)
               (&& (result-defined acc) (=> live (result-defined step))))])))

#| Skip inactive operands when a trace supplies a concrete decision. A symbolic
   decision still needs both terms, with definedness guarded by the decision.
   In either case the decision itself must be defined. |#
(define (interpret expr run state inputs bindings)
  (match expr
    [(list "fold-active" _ key mask initial body)
     (ordered-fold (run mask) (run initial) key body state inputs bindings)]
    [(list "fold-index" _ key) (result (cdr (hash-ref bindings key)) #t)]
    [(list "fold-value" _ key) (result (car (hash-ref bindings key)) #t)]
    [(list "state" _ name) (result (hash-ref state name) #t)]
    [(list "input" _ name) (result (hash-ref inputs name) #t)]
    [(list* "select-lane" _ _ index lanes)
     ;; The selection constructor bounds the index. A partial operand only
     ;; contributes to definedness when its lane wins.
     (define sel (run index))
     (define i (result-value sel))
     (define chosen
       (if (concrete? i)
           (run (list-ref lanes (bitvector->natural i)))
           (for/fold ([acc (run (car lanes))]) ([lane (cdr lanes)] [k (in-naturals 1)])
             (define hit (bveq i (bv k (type-of i))))
             (define v (run lane))
             (result (if hit (result-value v) (result-value acc))
                     (if hit (result-defined v) (result-defined acc))))))
     (result (result-value chosen) (&& (result-defined sel) (result-defined chosen)))]
    [(list "and" _ _ left right)
     (define lhs (run left))
     (define p (result-value lhs))
     (if (and (concrete? p) (not p))
         lhs
         (let ([rhs (run right)])
           (result (&& p (result-value rhs))
                   (&& (result-defined lhs) (=> p (result-defined rhs))))))]
    [(list "if" _ _ test yes no)
     (define guard (run test))
     (define p (result-value guard))
     (cond
       [(concrete? p)
        (define chosen (run (if p yes no)))
        (result (result-value chosen) (&& (result-defined guard) (result-defined chosen)))]
       [else
        (define t (run yes))
        (define f (run no))
        (result (if p (result-value t) (result-value f))
                (&& (result-defined guard) (if p (result-defined t) (result-defined f))))])]
    [(list* op type data children)
     (interpret-strict op type data (for/list ([child children]) (run child)))]))

#| Encode fixed priority with a logarithmic prefix and a one-hot projection.
   No lane is selected on an empty mask, so every output bit is zero. |#
(define (first-index requests index-type)
  (define width (bitvector-size (type-of requests)))
  (define index-width (bitvector-size index-type))
  #| Shift by a constant distance, discarding the high prefix bits. |#
  (define (shift x n)
    (if (= n width) (bv 0 width) (concat (extract (- width n 1) 0 x) (bv 0 n))))
  (define prefix
    (let loop ([x requests] [n 1])
      (if (>= n width) x (loop (bvor x (shift x n)) (* n 2)))))
  (define winner (bvand requests (bvnot (shift prefix 1))))
  (apply concat
         (for/list ([k (in-range (sub1 index-width) -1 -1)])
           (define lanes (for/sum ([i (in-range width)] #:when (bitwise-bit-set? i k))
                           (arithmetic-shift 1 i)))
           (bvnot (if (bveq (bvand winner (bv lanes width)) (bv 0 width)) (bv 1 1) (bv 0 1))))))

#| Search both suffix and full mask in lane order. Later iterations overwrite
   higher lanes, so the first live suffix lane wins even when lane zero is live. |#
(define (circular-index requests start)
  (define zero (bv 0 (type-of start)))
  (define-values (first suffix found)
    (for/fold ([first zero] [suffix zero] [found #f])
              ([i (in-range (sub1 (bitvector-size (type-of requests))) -1 -1)])
      (define lane (bv i (type-of start)))
      (define live (bveq (extract i i requests) (bv 1 1)))
      (define eligible (&& live (bvule start lane)))
      (values (if live lane first) (if eligible lane suffix) (|| eligible found))))
  (if found suffix first))

#| Shift at the larger width so an oversized selector can never alias a live lane. |#
(define (singleton width index)
  (define w (max width (bitvector-size (type-of index))))
  (extract (sub1 width) 0 (bvshl (bv 1 w) (zero-extend index (bitvector w)))))

#| Combine already evaluated operands and their domain obligations for a strict operation. |#
(define (interpret-strict op type data args)
  (define vals (map result-value args))
  (define all-defined (andmap result-defined args))
  (match (cons op vals)
    [(list "literal") (result (literal type data) #t)]
    [(list "watched-address") (result (watched-address data) #t)]
    [(list "guarded" predicate value) (result value (&& predicate all-defined))]
    [(list "bits-equal" p q) (result (bveq p q) all-defined)]
    [(list "bits-and" p q) (result (bvand p q) all-defined)]
    [(list "bits-or" p q) (result (bvor p q) all-defined)]
    [(list "bits-xor" p q) (result (bvxor p q) all-defined)]
    [(list "transpose" word) (result (transpose-word word data) all-defined)]
    [(list "vec-update" word index cell) (result (replace-cell word data index cell) all-defined)]
    [(list "active-lane" word index)
     (define stride (quotient (bitvector-size (type-of word)) data))
     (define lo (* (bitvector->natural index) stride))
     (define cell (extract (sub1 (+ lo stride)) lo word))
     (result (if (equal? type '("bool")) (bveq cell (bv 1 1)) cell) all-defined)]
    [(list "mask-from-index" index) (result (singleton (second type) index) all-defined)]
    [(list "select-circular" requests start)
     (result (if (host-equal? start (bv 0 (type-of start)))
                 (first-index requests (type-of start))
                 (circular-index requests start)) all-defined)]
    [(list "bits-add" p q) (result (bvadd p q) all-defined)]
    [(list "signed-product" p q)
     (define wide (bitvector (second type)))
     (result (bvmul (sign-extend p wide) (sign-extend q wide)) all-defined)]
    [(list "sign-extend" p) (result (sign-extend p (bitvector (second type))) all-defined)]
    [(list "bits-sub" p q) (result (bvsub p q) all-defined)]
    [(list "bits-concat" high low) (result (concat high low) all-defined)]
    [(list "bits-ule" p q) (result (bvule p q) all-defined)]
    [(list "count" (sequence-value n _)) (result n all-defined)]
    [(list "bits-slice" word) (result (extract (+ data (second type) -1) data word) all-defined)]
    [(list "not" p) (result (! p) all-defined)]
    [(list "sequence-concat" (sequence-value n older) (sequence-value m younger))
     (define capacity (+ (length older) (length younger)))
     (define wide (bitvector (integer-length capacity)))
     ;; Insert the younger cells immediately after the live older prefix; padding is not observable.
     (define slots
       (for/list ([i (in-range capacity)])
         (for/fold ([cell (if (< i (length older)) (list-ref older i) (last younger))])
                   ([word younger] [j (in-naturals)] #:when (<= 0 (- i j) (length older)))
           (if (bveq n (bv (- i j) (type-of n))) word cell))))
     (result (sequence-value (bvadd (zero-extend n wide) (zero-extend m wide)) slots) all-defined)]
    [(list "at-least" q) (result (bvuge (sequence-value-count q) (count-bv data q)) all-defined)]
    [(list* (or "front" "tail" "append") q rest)
     (match-define (sequence-value n slots) q)
     (define empty (bveq n (count-bv 0 q)))
     (define full (bveq n (count-bv (length slots) q)))
     (match op
       ["front" (result (car slots) (&& all-defined (! empty)))]
       ["tail" (result (sequence-value (bvsub n (count-bv 1 q)) (append (cdr slots) (list (last slots))))
                       (&& all-defined (! empty)))]
       ["append" (result (sequence-value (bvadd n (count-bv 1 q))
                                         (for/list ([old slots] [i (in-naturals)])
                                           (if (bveq n (count-bv i q)) (car rest) old)))
                         (&& all-defined (! full)))])]))

#| Allocate independent terms for every field of a specialized schema. |#
(define (fresh-fields schema)
  (for/hash ([(name type) schema]) (values name (fresh type))))

#| Allocate a distinct abstract state for one occurrence, not an implicit initial state. |#
(define (symbolic-spec-state snapshot) (fresh-fields (hash-ref snapshot "state")))

#| Monitors require fixed seeds. A cycle projection must work for every resetless seed. |#
(define (spec-initial-state snapshot #:arbitrary? [allow? #f])
  (for/hash ([(name sort) (hash-ref snapshot "state")])
    (define seed (hash-ref (hash-ref snapshot "initial") name))
    (when (and (eq? seed 'arbitrary) (not allow?))
      (error 'spec-initial-state "arbitrary field ~a has no fixed initial value" name))
    (values name (if (eq? seed 'arbitrary) (fresh sort) (literal sort seed)))))

#| Check solver sorts and shapes without assuming any domain predicate on symbolic counts. |#
(define (fits? type v)
  (match type
    [(list "bool") (boolean? v)]
    [(list "bits" width) (equal? (type-of v) (bitvector width))]
    [(list "seq" cap elem)
     (and (sequence-value? v) (fits? (list "bits" (integer-length cap)) (sequence-value-count v))
          (= cap (length (sequence-value-slots v)))
          (andmap (lambda (slot) (fits? elem slot)) (sequence-value-slots v)))]))

#| Give every declared event independent symbolic presence and typed data. |#
(define (fresh-event-sample sampler)
  (for/hash ([(name field) (hash-ref sampler "events")])
    (values name (observation (fresh '("bool")) (fresh (second (second field)))))))

#| Validate external observations against the sampler. An omitted event is absent; padding
   never distinguishes two absent events and never suppresses a present false or zero. |#
(define (checked-event-sample sampler supplied)
  (define fields (hash-ref sampler "events"))
  (unless (hash? supplied) (error 'transaction-step "expected a map of events"))
  (define given
    (for/hash ([(k v) supplied])
      (unless (and (string? k) (hash-has-key? fields (string->immutable-string k)))
        (error 'transaction-step "unknown event in sample: ~a" k))
      (values (string->immutable-string k) v)))
  (for/hash ([(name field) fields])
    (define sort (second (second field)))
    (define zero (literal sort (match sort [(list "bool") #f] [(list "bits" _) 0] [_ '()])))
    (define v (hash-ref given name (lambda () (observation #f zero))))
    (unless (and (observation? v) (boolean? (observation-care v)) (fits? sort (observation-value v)))
      (error 'transaction-step "mistyped event: ~a" name))
    (values name (observation (observation-care v) (if (observation-care v) (observation-value v) zero)))))

#| Flatten a checked event sample only at the private monitor-interpreter boundary. |#
(define (monitor-event-inputs monitor sample)
  (define inputs (hash-ref monitor "inputs"))
  (for/fold ([fields (hash)]) ([(name v) sample])
    (define present (string->immutable-string (string-append name ".present")))
    (define data (string->immutable-string (string-append name ".data")))
    (define with-presence (if (hash-has-key? inputs present) (hash-set fields present (observation-care v)) fields))
    (if (hash-has-key? inputs data) (hash-set with-presence data (observation-value v)) with-presence)))

#| Reject missing, extra, or mistyped pins; only offer evaluation permits partial input bindings. |#
(define (check-fields schema bindings [partial? #f])
  (unless (or partial? (= (hash-count schema) (hash-count bindings)))
    (error 'spec-binding "incomplete or mistyped spec binding"))
  (for ([(k v) bindings])
    (unless (and (hash-has-key? schema k) (fits? (hash-ref schema k) v))
      (error 'spec-binding "incomplete or mistyped spec binding: ~a expected ~a, got ~a"
             k (hash-ref schema k #f) (type-of v)))))

#| Compute care, value and definedness from the same pre-edge environment. |#
(define (view fields run [masks (hash)])
  (for/fold ([obs (hash)] [ok #t]) ([(name pair) fields])
    (define care (run (first pair)))
    (define payload (run (second pair)))
    (define mask (and (hash-has-key? masks name) (run (hash-ref masks name))))
    (define sample
      (if mask
          (masked-observation (result-value care) (result-value payload) (result-value mask))
          (observation (result-value care) (result-value payload))))
    (values (hash-set obs name sample)
            (&& ok (result-defined care)
                (=> (result-value care)
                    (&& (result-defined payload) (or (not mask) (result-defined mask))))))))

#| Settle one scheduled output with its care and payload dependencies. An uncared
   wire is a fresh physical value, shared by all consumers of this evaluation. |#
(define (spec-pin-at snapshot port state available)
  (check-fields (hash-ref snapshot "state") state)
  (check-fields (hash-ref snapshot "inputs") available #t)
  (define field (hash-ref (hash-ref snapshot "outputs") port))
  (define-values (obs ok) (view (hash port field) (make-evaluator state available)
                                (hash-ref snapshot "output_masks" (hash))))
  (define offer (hash-ref obs port))
  (define sort (second (second field)))
  (define value (observation-value offer))
  (values (cond
            [(not (observation-care offer)) (fresh sort)]
            [(masked-observation? offer)
             (define mask (masked-observation-mask offer))
             (bvor (bvand value mask) (bvand (fresh sort) (bvnot mask)))]
            [else value]) ok))

#| Step explicitly wired old state and inputs, including previously produced successor terms. |#
(define (spec-edge-at snapshot state inputs)
  (check-fields (hash-ref snapshot "state") state)
  (check-fields (hash-ref snapshot "inputs") inputs)
  (define run (make-evaluator state inputs))
  (define-values (outputs out-ok) (view (hash-ref snapshot "outputs") run
                                       (hash-ref snapshot "output_masks" (hash))))
  (define-values (events event-ok) (view (hash-ref snapshot "events") run))
  (define-values (next next-ok)
    (for/fold ([after state] [ok #t]) ([(name expr) (hash-ref snapshot "updates")])
      (define rhs (run expr))
      (values (hash-set after name (result-value rhs)) (&& ok (result-defined rhs)))))
  (edge state inputs (andmap legal-value? (append (hash-values state) (hash-values inputs)))
        outputs events next (&& out-ok event-ok next-ok)))

#| Build a one-edge formula on independent old state and inputs, without asserting any obligation. |#
(define (symbolic-spec-edge snapshot)
  (spec-edge-at snapshot (symbolic-spec-state snapshot) (fresh-fields (hash-ref snapshot "inputs"))))

#| Evaluate named scalar input predicates without asserting them in the ambient VC. |#
(define (spec-input-assumptions model inputs)
  (define run (make-evaluator (hash) inputs))
  (for/hash ([(name expr) (hash-ref model "assumptions")])
    (define pred (run expr))
    (values name (&& (result-defined pred) (result-value pred)))))

#| Settle the actual wires without advancing state. Until a child's input contract is
   established, each of its output pins is one unconstrained value shared by all sinks. |#
(define (wired-sample-at graph children states inputs open-sites)
  (check-fields (hash-ref graph "inputs") inputs)
  (define expected (hash-ref graph "children"))
  (unless (and (= (hash-count children) (hash-count expected))
               (for/and ([(site model) children]) (equal? model (hash-ref expected site #f)))
               (equal? (sort (hash-keys children) string<?) (sort (hash-keys states) string<?)))
    (error 'wired-edge-at "child models or occurrence states do not match graph"))
  (define drivers (hash-ref graph "wires"))
  #| Qualify names with immutable strings for the cross-language snapshot maps. |#
  (define (pin-name site port) (string->immutable-string (string-append site "." port)))
  #| Read just the inputs on which the scheduled output or complete edge depends. |#
  (define (bind site ports)
    (for/hash ([p ports]) (values p (wire (pin-name site p)))))
  (define offers (for/hash ([row (hash-ref graph "order")])
                   (values (pin-name (first row) (second row)) row)))
  (define nets (hash-copy inputs))
  (for* ([site open-sites] [(port field) (hash-ref (hash-ref children site) "outputs")])
    (hash-set! nets (pin-name site port) (fresh (second (second field)))))
  (define defined #t)
  #| Read the physical driver of this sink. |#
  (define (wire sink) (offer (hash-ref drivers sink)))
  #| Evaluate a source once, following the checked care and value dependencies of its offer. |#
  (define (offer source)
    (hash-ref! nets source
               (lambda ()
                 (match-define (list site port deps) (hash-ref offers source))
                 (define-values (v safe)
                   (spec-pin-at (hash-ref children site) port (hash-ref states site) (bind site deps)))
                 (set! defined (&& defined safe))
                 v)))
  ;; Unused local outputs must also be defined.
  (for ([row (hash-ref graph "order")]) (offer (pin-name (first row) (second row))))
  (values (for/hash ([p (hash-ref graph "outputs")]) (values p (wire p)))
          (for/hash ([(site child) children])
            (values site (bind site (hash-keys (hash-ref child "inputs")))))
          defined))

#| Every occurrence steps from old state on the same fully connected pre-edge sample. |#
(define (wired-edge-at graph children states inputs)
  (define-values (pins samples defined) (wired-sample-at graph children states inputs '()))
  (values pins
          (for/hash ([(site child) children])
            (values site (spec-edge-at child (hash-ref states site) (hash-ref samples site))))
          defined))
