#lang rosette
#| Proves specialized RSPECL leaves against RTL and composes their seals at direct child occurrences. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match "proof.rkt" "rtl-boundary.rhm" "trace-proof.rkt" "cycle-proof.rkt"
         (only-in "../rhodium/formal/refinement.rkt" prove-leaf prove-parent check-refinement-phase! view-agrees?)
         (only-in "../rhodium/formal/wiring.rhm" proof_cut)
         (only-in "../rhodium/frontend/layers/bool.rhm" Bool)
         (only-in "../rhodium/formal/transaction-induction.rkt" projection-related? equivalent-value?)
         (only-in "../rhodium/formal/spec.rhm" spec_snapshot)
         "../rhodium/formal/spec-engine.rkt")
(provide prove-design prove-design-cycle make-design-prover (rename-out [prove-design prove_design]) child_definition)

#| Evaluate stateless hint IR on exactly its declared hardware sources. |#
(define (sample model lookup)
  (spec-edge-at model (hash)
    (for/hash ([(k sort) (hash-ref model "inputs")])
      (define value (lookup k))
      (values k (if (equal? sort '("bool")) (typed sort value) value)))))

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

#| Certify the cycle observations against physical RTL independently of any chosen transaction monitor. |#
(define (prove-rtl-cycle top root cycle view hints [cut #f] [evidence #f])
  (match-define (list relation physical side laws) hints)
  (when (and side (not cut)) (error 'prove-design "local edge checks require a parent cut"))
  (define model (spec_snapshot cycle))
  (when laws (check-reference model laws))
  (define events (and view (let-values ([(sampler _monitor _ins _outs) (transaction_parts view)])
                             (spec_snapshot sampler))))
  #| Resolve cut state by occurrence, never by a generated hierarchy path. |#
  (define (cut-state registers key)
    (match-define (list _ site name) (regexp-match #px"^([^.]+)[.](.+)$" key))
    (hash-ref (hash-ref registers site) name))
  #| State relations cannot see physical pins or successor bindings. |#
  (define (project registers)
    #| A cut exposes each occurrence's abstract history and only this parent's physical locals. |#
    (define (read-state key)
      (cond
        [cut (cut-state registers key)]
        [else (hash-ref registers (string-append root "." key))]))
    (sample relation read-state))
  #| Recheck guarded fields and invariants against the successor as well as the predecessor. |#
  (define (related registers abstract)
    (projection-related? (project registers) #t abstract))
  #| Only edge assertions may compare pre-edge pins and local D inputs with the current state. |#
  (define (checks before after inputs outputs)
    (sample side
            (lambda (key)
              (cond [(hash-has-key? inputs key) (hash-ref inputs key)]
                    [(hash-has-key? outputs key) (hash-ref outputs key)]
                    [(regexp-match #px"^@next[.]" key)
                     (hash-ref (hash-ref after "@local") (substring key 6))]
                    [else (cut-state before key)]))))
  #| Compute care and event payloads independently of expected values, on the pre-edge RTL sample. |#
  (define (observe ports inputs)
    #| Both maps describe the same edge; pin names are disjoint across directions. |#
    (define (pin k) (hash-ref inputs k (lambda () (hash-ref ports k))))
    (define actual (sample physical pin))
    ;; An explicit physical event map is complete. Otherwise reuse the contract's pin sampler.
    (define transfers (if (and events (zero? (hash-count (edge-events actual)))) (sample events pin) actual))
    (define outs
      (for/hash ([(k field) (hash-ref model "outputs")])
        (define mask (hash-ref (edge-outputs actual) k))
        (values k (observation (observation-value mask) (typed (second (second field)) (hash-ref ports k))))))
    (values outs (for/hash ([k (hash-keys (hash-ref model "events"))])
                   (values k (hash-ref (edge-events transfers) k)))
            (&& (edge-defined actual) (edge-defined transfers))))
  (if cut
      (prove-parent cut cycle observe #:relation related #:child-evidence evidence #:projection project
                    #:checks (and side checks))
      (prove-leaf top cycle interface_prefixes observe #:relation (and relation related))))

#| Certify a pin-level contract independently of any transaction-only proof for the same design.
   A child is always proved on its actual specialization, with independent state at each site. |#
(define (prove-design-cycle top specification)
  (certify-cycle top specification #f))

#| Dual declarations expose a second plan without changing the shape of the transaction plan. |#
(define (dual-plan? constructor)
  (define-values (_ keywords) (procedure-keywords constructor))
  (and keywords (memq '#:cycle_plan keywords)))

#| Reuse a checked plan when dispatching from the automatic design prover. |#
(define (certify-cycle top specification root-plan)
  (define cache (make-hasheq))
  #| Only declarations with independent cycle and transaction plans need a plan selector. |#
  (define (visit definition constructor)
    (hash-ref! (hash-ref! cache definition make-hasheq) constructor
      (lambda ()
        (define plan (cond [(and root-plan (eq? definition top)) root-plan]
                           [(dual-plan? constructor)
                            (constructor definition #:proof_plan #t #:cycle_plan #t)]
                           [else (constructor definition #:proof_plan #t)]))
        (match plan
          [(list "leaf" root cycle view _ hints) (prove-rtl-cycle definition root cycle view hints)]
          [(list "induction" root cycle view sites hints)
           (cond
             [(zero? (hash-count sites)) (prove-rtl-cycle definition root cycle view hints)]
             [else
              (define-values (models evidence)
                (for/fold ([models (hash)] [results '()]) ([(site child-spec) sites])
                  (define child (child_definition definition site))
                  (values (hash-set models site (child-spec child)) (cons (visit child child-spec) results))))
              (prove-rtl-cycle definition root cycle view hints
                (proof_cut definition models Bool interface_prefixes #:by_site #t) evidence)])]
          [_ (error 'prove-design-cycle "expected an inductive RTL refinement")]))))
  (visit top specification))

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
                    (and (or direct-trace? (equal? (car plan) "project")) (eq? children automatic-children)))
          (error 'prove-design "#:from requires a projected monitor or sealed trace and cannot be combined with #:children"))
        (match plan
          [(list "induction" _ _ _ bindings _)
           (unless (and (eq? children automatic-children) (zero? (hash-count choices)))
             (error 'prove-design "inductive cycle proofs require automatic nominal children"))
           (certify-cycle definition spec plan)]
          [(list "cycle" model (list bindings mapping invariants history interval))
           (check-sites (hash-keys bindings))
           (unless (zero? (hash-count choices))
             (error 'prove-design "cycle refinements require nominal children"))
           (prove-cycle definition spec model mapping invariants history interval
             (for/hash ([(site constructor) bindings])
               (define child (child_definition definition site))
               (define evidence (if (eq? children automatic-children)
                                    (visit child constructor) (hash-ref children site)))
               (values site (checked-cycle child constructor evidence))))]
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
           (derive-transaction (prove-design-cycle definition cycle-spec) definition view 'adjacent-samples)]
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
  (define result
    (visit top specification supplied source
           (for/hash ([(path impl) implementations]) (values path impl))))
  ;; Check the private pin-level plan only for a default root query. Supplying a seal
  ;; or choosing a transaction implementation must never reopen the child RTL.
  (when (and (dual-plan? specification) (eq? supplied automatic-children)
             (eq? source automatic-children) (zero? (hash-count implementations)))
    (hash-ref! (hash-ref! proved top make-hash) (list 'cycle specification)
               (lambda () (prove-design-cycle top specification))))
  result)
