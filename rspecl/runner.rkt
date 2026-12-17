#lang rosette
#| Proves specialized RSPECL leaves against RTL and composes their seals at direct child occurrences. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match racket/string "proof.rkt" "rtl-boundary.rhm" "trace-proof.rkt"
         (only-in "../rhodium/formal/refinement.rkt" prove-leaf check-refinement-phase!)
         (only-in "../rhodium/formal/transaction-induction.rkt" projection-related?)
         (only-in "../rhodium/formal/spec.rhm" spec_snapshot)
         "../rhodium/formal/spec-engine.rkt")
(provide prove-design make-design-prover (rename-out [prove-design prove_design]) child_definition)

;; A proof of a property is never a replacement for its source seal.
(struct inductive-theorem (top))

#| Check the product of an independent observer and the public event machine.
   Start at declared initial histories; resets are ordinary admitted transitions.
   Each fresh observer choice is universal in the preservation and safety queries. |#
(define (prove-observer top seal view build)
  (unless (transaction-for? seal top view)
    (error 'induction "expected unconditional evidence for this occurrence and view"))
  (define-values (sampler monitor _i _o) (transaction_parts view))
  (define model (spec_snapshot monitor))
  (define prior (symbolic-spec-state model))
  (define batch (checked-event-sample (spec_snapshot sampler) (fresh-transaction-events view)))
  (define-values (admitted successor) (transaction-step seal view prior batch))
  (match-define (list invariant transition) (build view))
  (define relation (spec_snapshot invariant))
  (define machine (spec_snapshot transition))
  (define old (symbolic-spec-state machine))
  #| Invariants only read pre- or post-state pairs, never current events or choices. |#
  (define (related history observer)
    (define e (spec-edge-at relation observer
                (for/hash ([key (hash-keys (hash-ref relation "inputs"))])
                  (values key (hash-ref history (substring key (string-length "abstract.")))))))
    (&& (edge-legal e) (edge-defined e)
        (for/fold ([ok #t]) ([o (hash-values (edge-outputs e))])
          (&& ok (observation-value o)))))
  (define events
    (for*/hash ([(k v) batch] [suffix '(".present" ".data")])
      (values (string-append "event." k suffix)
              (if (equal? suffix ".present") (event-present v) (event-data v)))))
  (define step (spec-edge-at machine old
                 (for/hash ([(key sort) (hash-ref machine "inputs")])
                   (values key (if (string-prefix? key "choice:")
                                (hash-ref (fresh-fields (hash key sort)) key)
                                (hash-ref events key))))))
  (define domain (&& admitted (related prior old)))
  (check-refinement-phase! 'observer-initial #t
    (list (cons 'invariant (related (spec-initial-state model) (spec-initial-state machine)))))
  (check-refinement-phase! 'observer-step domain
    (append (list (cons 'defined (edge-defined step))
                  (cons 'invariant (related successor (edge-next step))))
            (for/list ([(k v) (edge-outputs step)]) (cons k (observation-value v)))))
  ;; Feasibility is separate from the induction hypothesis; a cover never restricts safety.
  (for ([(k v) (edge-events step)])
    (check-refinement-phase! (format "observer-cover/~a" k)
                             (&& domain (observation-value v)) '()))
  (inductive-theorem top))

#| Logical Booleans may arrive as one physical bit; never truncate a wider pin or register. |#
(define (typed sort v)
  (match sort
    [(list "bool") (cond [(boolean? v) v] [((bitvector 1) v) (bveq v (bv 1 1))]
                         [else (error 'prove-design "expected Boolean pin or register")])]
    [(list "bits" w) (unless ((bitvector w) v) (error 'prove-design "expected ~a physical bits" w)) v]))

#| Evaluate stateless hint IR on exactly its declared hardware sources. |#
(define (sample model lookup)
  (spec-edge-at model (hash)
    (for/hash ([(k sort) (hash-ref model "inputs")])
      (values k (typed sort (lookup k))))))

#| Certify the cycle observations against physical RTL independently of any chosen transaction monitor. |#
(define (prove-rtl-cycle top root cycle view hints)
  (match-define (list relation physical) hints)
  (define model (spec_snapshot cycle))
  (define-values (sampler _monitor _ins _outs) (transaction_parts view))
  (define events (spec_snapshot sampler))
  #| Register names refer to this elaboration, not a generated instance path in a test. |#
  (define (related registers abstract)
    (projection-related?
     (sample relation (lambda (k) (hash-ref registers (string-append root "." k)))) #t abstract))
  #| Compute care and event payloads independently of expected values, on the pre-edge RTL sample. |#
  (define (observe ports inputs)
    #| Both maps describe the same edge; pin names are disjoint across directions. |#
    (define (pin k) (hash-ref inputs k (lambda () (hash-ref ports k))))
    (define actual (sample physical pin))
    ;; An explicit physical event map is complete. Otherwise reuse the contract's pin sampler.
    (define transfers (if (zero? (hash-count (edge-events actual))) (sample events pin) actual))
    (define outs
      (for/hash ([(k field) (hash-ref model "outputs")])
        (define mask (hash-ref (edge-outputs actual) k))
        (values k (observation (observation-value mask) (typed (second (second field)) (hash-ref ports k))))))
    (values outs (for/hash ([k (hash-keys (hash-ref model "events"))])
                   (values k (hash-ref (edge-events transfers) k)))
            (&& (edge-defined actual) (edge-defined transfers))))
  (prove-leaf top cycle interface_prefixes observe #:relation (and relation related)))

(define automatic-children (gensym 'automatic-children))

#| Prove the top using either an exact map of immediate child seals or recursive certification.
   Each cut still checks its RTL occurrences and allocates independent histories. |#
(define (prove-design top specification #:children [supplied automatic-children] #:from [source automatic-children]
                      #:implementations [implementations (hash)])
  (certify top specification supplied source implementations (make-hasheq) #f))

#| Reuse only automatic proofs within one design query. Explicit seals never enter this cache.
   A resolver can propose a proof for a shared cut, but the issuer still checks its entire public IR. |#
(define (make-design-prover resolve)
  (define proved (make-hasheq))
  (lambda (top specification #:implementations [choices (hash)])
    (certify top specification automatic-children automatic-children choices proved resolve)))

#| Cache by live definition, contract and descendant choices, never by a printed family name. |#
(define (certify top specification supplied source implementations proved resolve)
  (unless (or (eq? supplied automatic-children) (hash? supplied))
    (raise-argument-error 'prove-design "occurrence-to-contract hash for #:children" supplied))
  (unless (and (hash? implementations)
               (for/and ([(path spec) implementations])
                 (and (list? path) (pair? path) (andmap string? path) (procedure? spec))))
    (error 'prove-design "expected occurrence paths mapped to implementation specs"))
  (when (and (positive? (hash-count implementations))
             (not (and (eq? supplied automatic-children) (eq? source automatic-children))))
    (error 'prove-design "implementation choices require automatic certification"))
  #| Dispatch on checked proof data, never the circuit name, depth, or endpoint protocol. |#
  (define (visit definition spec [children automatic-children] [from automatic-children] [choices (hash)])
    #| In supplied mode even an empty map is authoritative: no missing site is proved on demand. |#
    (define (check-sites sites)
      (for ([path (hash-keys choices)])
        (unless (member (car path) sites)
          (error 'prove-design "unknown implementation occurrence: ~a" path)))
      (unless (or (eq? children automatic-children)
                  (and (= (length sites) (hash-count children))
                       (andmap (lambda (site) (hash-has-key? children site)) sites)))
        (error 'prove-design "#:children expected occurrences ~a; received ~a" sites (hash-keys children))))
    #| Issuers below validate the seal's view, physical specialization and premises in both modes. |#
    (define (child-seal site child child-spec)
      #| Explicit overrides win. A nominal cut already names the exact spec to prove. |#
      (define (default-spec)
        (if (and resolve (shared_expectation (child-spec child #:transaction_view #t)))
            (resolve child)
            child-spec))
      (if (eq? children automatic-children)
          (visit child (hash-ref choices (list site) default-spec) automatic-children automatic-children
                 (for/hash ([(path impl) choices] #:when (and (equal? (car path) site) (pair? (cdr path))))
                   (values (cdr path) impl)))
          (hash-ref children site)))
    #| A theorem or projection consumes one seal for its source. Only omission authorizes
       recursive certification; the consumer checks supplied evidence without a retry. |#
    (define (source-seal subject source-spec)
      (unless (eq? children automatic-children) (check-sites '()))
      (if (eq? from automatic-children)
          (visit subject source-spec automatic-children automatic-children choices)
          from))
    ;; A different set of descendant choices must not hit another occurrence's cached result.
    (hash-ref! (hash-ref! proved definition make-hash) (list spec choices)
      (lambda ()
        (define plan (spec definition #:proof_plan #t))
        (define direct-trace? (match plan [(list "traces" #f _ _ _) #t] [_ #f]))
        (unless (or (eq? from automatic-children)
                    (and (or direct-trace? (member (car plan) '("project" "induction"))) (eq? children automatic-children)))
          (error 'prove-design "#:from requires a projected monitor or sealed theorem and cannot be combined with #:children"))
        (match plan
          [(list "induction" base build)
           (prove-observer definition (source-seal definition base)
                           (base definition #:transaction_view #t) build)]
          [(list "traces" #f subject source-spec cases)
           (prove-traces definition #f subject (source-seal subject source-spec)
                         (source-spec subject #:transaction_view #t) cases)]
          [(list "traces" site child child-spec cases)
           (check-sites (list site))
           (prove-traces definition site child (child-seal site child child-spec)
                         (child-spec child #:transaction_view #t) cases)]
          [(list "project" base target history)
           (project-transaction definition (source-seal definition base) target history)]
          [(list "leaf" root cycle view projection hints)
           (check-sites '())
           (derive-transaction (prove-rtl-cycle definition root cycle view hints) definition view projection)]
          [(list "adjacent" view cycle-spec)
           (check-sites '())
           (match (cycle-spec definition #:proof_plan #t)
             [(list "leaf" root cycle base _ hints)
              (derive-transaction (prove-rtl-cycle definition root cycle base hints) definition view 'adjacent-samples)]
             [_ (error 'prove-design "adjacent samples require a proved RTL cycle leaf")])]
          [(list "forward" contract site child-spec requirement)
           (check-sites (list site))
           (define child (child_definition definition site))
           (prove-forwarded-transaction definition contract site (child-seal site child child-spec)
                                        (child-spec child #:transaction_view #t) #:requires requirement)]
          [(list* "parent" view bindings requirement suppliers domain resolvers)
           (check-sites (hash-keys bindings))
           (prove-transaction definition view
             (for/hash ([(site binding) bindings])
               (match-define (list child child-spec) binding)
               (values site (child-seal site child child-spec))) #:requires requirement #:suppliers suppliers #:under domain
               #:resolve (match resolvers ['() #f] [(list r) r]))]))))
  ;; Match the immutable occurrence maps built by child-seal. A caller's mutable
  ;; options table must not become a cache key or miss an identical child proof.
  (visit top specification supplied source
         (for/hash ([(path impl) implementations]) (values path impl))))
