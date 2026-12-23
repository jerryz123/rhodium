#lang rosette
#| Proves specialized RSPECL leaves against RTL and composes their seals at direct child occurrences. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match racket/string "proof.rkt" "rtl-boundary.rhm" "trace-proof.rkt" "region.rkt" "cycle-proof.rkt"
         (submod "proof.rkt" cycle-evidence)
         (only-in "../rhodium/frontend/layers/bool.rhm" Bool)
         (only-in "../rhodium/formal/refinement.rkt" prove-leaf prove-composition check-refinement-phase! view-agrees?
                  call-with-refinement-solver)
         (only-in "../rhodium/formal/transaction-induction.rkt" equivalent-value?)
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

#| Evaluate stateless hint IR on exactly its declared hardware sources. |#
(define (sample model lookup)
  (spec-edge-at model (hash)
    (for/hash ([(k sort) (hash-ref model "inputs")])
      (values k (typed sort (lookup k))))))

#| Compare a pulse with silence on the same old state and every other input. A vacuous
   trigger, undefined alternative, or change to a cared observation or successor fails. |#
(define (check-reference model laws)
  (match-define (list claims inert) laws)
  (define e (symbolic-spec-edge model))
  (define old (edge-state e))
  (define pins (edge-inputs e))
  (define domain (&& (edge-legal e) (andmap values (hash-values (spec-input-assumptions model pins)))))
  (define predicates (spec-edge-at claims old pins))
  (define triggers (spec-edge-at inert old pins))
  (check-refinement-phase! 'reference domain
    (cons (cons 'defined (&& (edge-defined e) (edge-defined predicates) (edge-defined triggers)))
          (for/list ([(name o) (edge-outputs predicates)])
            (cons name (=> (observation-care o) (observation-value o))))))
  (for ([(name o) (edge-events predicates)])
    (check-refinement-phase! name (&& domain (observation-value o)) '()))
  (for ([(pin o) (edge-outputs triggers)])
    (define pulse (hash-ref pins pin))
    (unless (boolean? pulse) (error 'reference "inert requires a Boolean input: ~a" pin))
    (define inputs (hash-set pins pin #f))
    (define quiet (spec-edge-at model old inputs))
    (check-refinement-phase! pin (&& domain pulse (observation-value o))
      (list (cons 'legal (andmap values (hash-values (spec-input-assumptions model inputs))))
            (cons 'defined (edge-defined quiet))
            (cons 'outputs (view-agrees? (edge-outputs e) (edge-outputs quiet)))
            (cons 'events (view-agrees? (edge-events e) (edge-events quiet)))
            (cons 'successor (for/fold ([ok #t]) ([(k v) (edge-next e)])
                               (&& ok (equivalent-value? v (hash-ref (edge-next quiet) k)))))))))

#| Decode boundary observations identically for a physical leaf and a wired composition. |#
(define (cycle-adapters cycle view hints [root #f])
  (match-define (list relation physical side laws)
    (match hints [(list rel pins) (list rel pins #f #f)] [_ hints]))
  (define model (spec_snapshot cycle))
  (when laws (check-reference model laws))
  (define events
    (and view (let-values ([(sampler _monitor _ins _outs) (transaction_parts view)])
                (spec_snapshot sampler))))
  (when (and (not events) (not (hash-empty? (hash-ref model "events")))
             (hash-empty? (hash-ref physical "events")))
    (error 'cycle "cycle events require physical event observations"))
  #| A parent can read its own registers and named child cycle state, never child registers. |#
  (define (state-value state k sort)
    (cond
      [root (typed sort (hash-ref state (string-append root "." k)))]
      [else
       (match (string-split k ".")
         [(list* "cycle" site path) (hash-ref (hash-ref state site) (string-join path "."))]
         [(list* "local" path) (typed sort (hash-ref (hash-ref state "@local") (string-join path ".")))])]))
  #| Bind a physical state relation at the old or successor edge. |#
  (define (project state)
    (spec-edge-at relation (hash)
      (for/hash ([(k sort) (hash-ref relation "inputs")])
        (values k (state-value state k sort)))))
  #| Check side conditions against actual pre-edge wires and next register inputs. |#
  (define (checks ports inputs before after)
    (spec-edge-at side (hash)
      (for/hash ([(k sort) (hash-ref side "inputs")])
        (values k
          (cond [(string-prefix? k "@next.") (state-value after (substring k 6) sort)]
                [(and relation (hash-has-key? (hash-ref relation "inputs") k)) (state-value before k sort)]
                [else (typed sort (hash-ref inputs k (lambda () (hash-ref ports k))))])))))
  #| Compute care and event payloads independently of expected values, on the pre-edge RTL sample. |#
  (define (observe ports inputs old)
    #| Both maps describe the same edge; pin names are disjoint across directions. |#
    (define (pin k) (hash-ref inputs k (lambda () (hash-ref ports k))))
    ;; A recorder may only promise readback while its pre-edge valid bit is set.
    (define actual
      (spec-edge-at physical (hash)
        (for/hash ([(k sort) (hash-ref physical "inputs")])
          (values k (if (and relation (hash-has-key? (hash-ref relation "inputs") k))
                        (state-value old k sort) (typed sort (pin k)))))))
    ;; An explicit physical event map is complete. Otherwise reuse the contract's pin sampler.
    (define transfers (if (and events (hash-empty? (edge-events actual))) (sample events pin) actual))
    (define outs
      (for/hash ([(k field) (hash-ref model "outputs")])
        (define mask (hash-ref (edge-outputs actual) k))
        (values k (observation (observation-value mask) (typed (second (second field)) (hash-ref ports k))))))
    (values outs (for/hash ([k (hash-keys (hash-ref model "events"))])
                   (values k (hash-ref (edge-events transfers) k)))
            (&& (edge-defined actual) (edge-defined transfers))))
  (values observe (and relation project) (and side checks)))

#| Only leaves open an RTL transition and name its register bank. |#
(define (prove-rtl-cycle top root cycle view hints #:check-rsim? [check-rsim? #f])
  (define-values (observe project checks) (cycle-adapters cycle view hints root))
  (prove-leaf top cycle interface_prefixes observe #:projection project #:checks checks
              #:check-rsim? check-rsim?))

#| Issue just the exact leaf transition for simulation. The register mapping
   must be an unconditional identity, not a derived relation or history.
   Reuse the same constructed model for the proof and the returned snapshot. |#
(module+ simulation
  (provide certified-packed-leaf)
  #| A consumer may depend on a single proven producer. Leave every other
     input free and prove all assumptions, including their definedness, for
     arbitrary old producer state. Never assume an accepting transfer. |#
  (define (check-link producer pin model)
    (define port (car (hash-keys (hash-ref producer "outputs"))))
    (define-values (value defined)
      (spec-pin-at producer port (symbolic-spec-state producer)
                   (fresh-fields (hash-ref producer "inputs"))))
    (define inputs (hash-set (fresh-fields (hash-ref model "inputs")) pin value))
    (check-refinement-phase! 'simulation-link #t
      (cons (cons "producer-defined" defined)
            (hash->list (spec-input-assumptions model inputs)))))

  #| Check a direct storage projection or a stateless leaf. Only a
     certified driver may discharge input assumptions. Physical care must
     cover every bit on every edge. |#
  (define (certified-packed-leaf top plan producer pin)
    (match plan
      [(list "leaf" root cycle view _ (and hints (list relation physical)))
       (define model (spec_snapshot cycle))
       (define cells (hash-keys (hash-ref model "state")))
       (define projection
         (cond
           [producer (and (not relation) (null? cells) pin)]
           [(and (not relation) (null? cells)
                 (zero? (hash-count (hash-ref model "assumptions")))) #t]
           [(and relation (= 1 (length cells))
                 (zero? (hash-count (hash-ref model "assumptions")))
                 (equal? 0 (hash-ref (hash-ref model "initial") (car cells))))
            (match (hash-ref (hash-ref relation "outputs") (car cells))
              [(list (list "literal" _ #t) (list "input" sort path))
               (and (equal? sort (hash-ref (hash-ref model "state") (car cells))) path)]
              [_ #f])]
           [else #f]))
       (and projection
            (or (not relation) (zero? (hash-count (hash-ref model "output_masks"))))
            (zero? (hash-count (hash-ref model "events")))
            (for/and ([(key observation) (hash-ref model "outputs")])
              (and (equal? (first observation) '("literal" ("bool") #t))
                   (equal? (second (hash-ref (hash-ref physical "outputs") key))
                           '("literal" ("bool") #t))))
            (call-with-refinement-solver
             (lambda ()
               (when producer (check-link producer pin model))
               (prove-rtl-cycle top root cycle view hints #:check-rsim? #t)))
            (list model projection))]
      [_ #f])))

;; Keep the failing occurrence with a counterexample so a child failure cannot
;; accidentally satisfy an expected parent obligation with the same label.
(define proof-subject (make-continuation-mark-key))
(module+ diagnostics
  (provide failure-subject)
  #| Recover the innermost definition whose certification raised this failure. |#
  (define (failure-subject e)
    (continuation-mark-set-first (exn-continuation-marks e) proof-subject)))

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
        (error 'prove-design "#:children expected occurrences ~a; received ~a" (sort sites string<?) (sort (hash-keys children) string<?))))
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
    (with-continuation-mark proof-subject definition
      (hash-ref! (hash-ref! proved definition make-hash) (list spec choices)
        (lambda ()
          ;; Resolve each child once. Both obligations consume the same implementation
          ;; choices, but transaction histories never justify cycle predictions.
          (define-values (plan prove-cycle exchange-timing)
            (match (spec definition #:proof_plan #t)
              [(list "cycle-leaf" root cycle view hints parent)
               (values parent (lambda (_) (prove-rtl-cycle definition root cycle view hints)) #f)]
              [(list "cycle-parent" cycle view hints (and parent (list* (or "parent" "forward" "timing") _)))
               (define (build models) (cycle-adapters cycle view (hints models)))
               (match parent
                 ;; A temporal contract already opens the exact parent RTL and child pins.
                 [(list* "parent" _ _ (not #f) _) (values parent #f (list cycle build))]
                 [_ (values parent
                      (lambda (seals)
                        (prove-composition definition cycle interface_prefixes Bool
                          (for/hash ([(site evidence) seals]) (values site (child-cycle evidence site)))
                          build))
                      #f)])]
              [other (values other #f #f)]))
          #| Keep the cache empty until both the timing proof and monitor proof have succeeded. |#
          (define (finish seals check-monitor)
            (define proof (and prove-cycle (prove-cycle seals)))
            (define result (check-monitor))
            (if proof (with-cycle result proof) result))
          (define direct-trace? (match plan [(list "traces" #f _ _ _) #t] [_ #f]))
          (unless (or (eq? from automatic-children)
                      (and (or direct-trace? (member (car plan) '("project" "induction"))) (eq? children automatic-children)))
            (error 'prove-design "#:from requires a projected monitor or sealed theorem and cannot be combined with #:children"))
          (certify-protocols
           (match plan
            [(list "timing" cycle bindings)
             ;; A cycle-only parent needs the nominal child timing proofs.
             ;; It cannot assume any transaction history or monitor verdict.
             (check-sites (hash-keys bindings))
             (unless (hash-empty? choices) (error 'prove-design "cycle children require nominal proofs"))
             (define proofs
               (for/hash ([(site binding) bindings])
                 (match-define (list child constructor) binding)
                 (values site (if (eq? children automatic-children)
                                  (visit child constructor) (hash-ref children site)))))
             (timing (prove-cycle proofs) (hash-ref (spec_snapshot cycle) "assumptions"))]
            [(list* "region" bindings external models)
             (check-sites (hash-keys bindings))
             (define seals
               (for/hash ([(site binding) bindings])
                 (match-define (list child constructor) binding)
                 (values site (child-seal site child constructor))))
             (apply prove-region definition bindings seals external models)]
            [(list "transition" model bindings (list mapping invariants history interval))
             (check-sites (hash-keys bindings))
             (unless (hash-empty? choices) (error 'prove-design "transition children require nominal proofs"))
             (prove-transition definition spec model mapping invariants history interval
               (for/hash ([(site binding) bindings])
                 (match-define (list child constructor) binding)
                 (define proof (if (eq? children automatic-children)
                                   (visit child constructor) (hash-ref children site)))
                 (values site (checked-cycle child constructor proof))))]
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
             (define proof (prove-rtl-cycle definition root cycle view hints))
             (if view (with-cycle (derive-transaction proof definition view projection) proof)
                 (timing proof (hash-ref (spec_snapshot cycle) "assumptions")))]
            [(list "adjacent" view cycle-spec)
             ;; A cycle derived under a temporal or input premise must never
             ;; certify an unconditional stability claim. Reuse the same
             ;; occurrence proof for leaves and hierarchical sources.
             (define evidence (source-seal definition cycle-spec))
             (unless (null? (proof-conditions evidence))
               (error 'prove-design "adjacent samples require unconditional clocked cycle evidence"))
             (define proof (child-cycle evidence "adjacent samples"))
             (with-cycle (derive-transaction proof definition view 'adjacent-samples) proof)]
            [(list "forward" contract site child-spec requirement)
             (check-sites (list site))
             (define child (child_definition definition site))
             (define evidence (child-seal site child child-spec))
             (finish (hash site evidence)
               (lambda ()
                 (prove-forwarded-transaction definition contract site evidence
                                              (child-spec child #:transaction_view #t) #:requires requirement)))]
            [(list* "parent" view bindings requirement suppliers domain resolvers)
             (check-sites (hash-keys bindings))
             (define seals
               (for/hash ([(site binding) bindings])
                 (match-define (list child child-spec) binding)
                 (values site (child-seal site child child-spec))))
             (finish seals
               (lambda ()
                 (prove-paired-transaction definition view seals
                   #:requires requirement #:suppliers suppliers #:under domain
                   #:timing exchange-timing #:resolve (match resolvers ['() #f] [(list r) r]))))]))))))
  ;; Match the immutable occurrence maps built by child-seal. A caller's mutable
  ;; options table must not become a cache key or miss an identical child proof.
  (call-with-refinement-solver
   (lambda ()
     (visit top specification supplied source
            (for/hash ([(path impl) implementations]) (values path impl))))))
