#lang rosette
#| Certifies RTL cycle leaves and checks their transaction projections and pin exchanges. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [equal? host-equal?] [eq? host-eq?])
         "engine.rkt" "spec-engine.rkt" "transaction-induction.rkt" (only-in "snapshot.rhm" formal_snapshot cut_snapshot)
         (only-in "spec.rhm" spec_snapshot monitor_projection)
         (only-in "wiring.rhm" leaf_protocol leaf_layout))
(provide prove-leaf view-agrees? pack-pins unpack-pins)
(provide exn:fail:input-contract? exn:fail:input-contract-goal exn:fail:input-contract-inputs)
(provide check-batch-total! check-cycle-monitor! (rename-out [check-phase check-refinement-phase!]))
(provide check-rtl-exchange!)
(provide symbolic-wrapper-cut)

;; Private constructors. These are live elaboration identities, not transferable certificates.
;; A conditional result carries its current-input premises in the exact model snapshot.
(struct refinement-result (definition model protocol layout))
(struct exn:fail:input-contract exn:fail (goal inputs) #:transparent)

#| Pack the public logical samples in declared physical member order. |#
(define (pack-pins layout samples)
  (for/hash ([(pin fields) layout])
    (define words
      (for/list ([f fields])
        (define v (hash-ref samples (car f)))
        (cond [(boolean? v) (if v (bv 1 1) (bv 0 1))]
              [(bv? v) v] [else (bv v (cadr f))])))
    (values pin (foldl (lambda (v acc) (concat acc v)) (car words) (cdr words)))))

#| Recover logical bitvectors or naturals from the corresponding packed RTL outputs. |#
(define (unpack-pins layout pins)
  (for*/hash ([(pin fields) layout]
              [field (in-list fields)])
    (define packed (hash-ref pins pin))
    (define lo (apply + (map cadr (cdr (member field fields)))))
    (define hi (+ lo (cadr field)))
    (values (car field) (if (bv? packed) (extract (sub1 hi) lo packed) (bitwise-bit-field packed lo hi)))))

#| Reject hidden constraints from an observer, relation, or enclosing Rosette query. |#
(define (clean-vc!)
  (unless (host-equal? (vc) vc-true) (error 'refinement "unexpected ambient verification condition")))

#| Prove an unconditional pin sampler produces a defined, dense batch on every pin valuation.
   In particular a payload's presence guard is an obligation, not an environment restriction. |#
(define (check-batch-total! snapshot)
  (unless (and (zero? (hash-count (hash-ref snapshot "state")))
               (zero? (hash-count (hash-ref snapshot "assumptions")))
               (positive? (hash-count (hash-ref snapshot "outputs"))))
    (error 'batch-sampler "expected an unconditional stateless batch projection"))
  (define edge (symbolic-spec-edge snapshot))
  (check-phase 'batch-sampler #t
               (list (cons 'total (&& (edge-defined edge)
                                      (andmap observation-care (hash-values (edge-outputs edge))))))))

#| Interpret only the assumptions recorded in the contract being certified, on this query's sample. |#
(define (allowed-inputs? model inputs)
  (andmap identity (hash-values (spec-input-assumptions model inputs))))

#| Never issue evidence from an infeasible premise, failed obligation, or unknown solver answer. |#
(define (check-phase name premise goals #:inputs [inputs #f])
  (clean-vc!)
  (unless (sat? (solve (assert premise))) (error 'refinement "~a: infeasible or unknown domain" name))
  (for ([goal goals])
    (define answer (solve (assert (&& premise (! (cdr goal))))))
    (when (and inputs (string? (car goal)) (sat? answer))
      (define full (complete-solution answer (symbolics (hash-values inputs))))
      (define sample (for/hash ([(k v) inputs])
                       (define x (evaluate v full))
                       (values k (if (bv? x) (bitvector->natural x) x))))
      (raise (exn:fail:input-contract (format "~a/~a not proved: ~a" name (car goal) sample)
                                     (current-continuation-marks) (car goal) sample)))
    (unless (unsat? answer) (error 'refinement "~a/~a not proved: ~a" name (car goal) answer))))

#| Admit a conditional sibling only after independently proving its entire premise.
   Each round uses the same pins and old histories. Cyclic support cannot start a round. |#
(define (admit-exchanges! phase domain remaining verdicts)
  (unless (null? remaining)
    (check-phase phase domain '())
    ;; Check independent premises against the small domain first. In particular,
    ;; one queue's payload history need not enter its sibling's credit query.
    (define-values (proved pending)
      (partition (lambda (g) (unsat? (solve (assert (&& domain (! (cdr g))))))) remaining))
    (cond [(null? pending) (void)]
          [(null? proved) (check-phase phase domain pending)]
          [else (admit-exchanges! phase
                  (for/fold ([d domain]) ([g proved]) (&& d (hash-ref verdicts (car g))))
                  pending verdicts)])))

(module+ test
  (require rackunit)
  (define-symbolic first-ok second-ok boolean?)
  (define goals (list (cons 'second second-ok) (cons 'first first-ok)))
  (define verdicts (hash 'first second-ok 'second first-ok))
  (check-exn #rx"cycle/second not proved" (lambda () (admit-exchanges! 'cycle #t goals verdicts)))
  (check-not-exn (lambda () (admit-exchanges! 'ordered first-ok goals verdicts)))
  (check-not-exn (lambda () (admit-exchanges! 'ordered first-ok (reverse goals) verdicts))))

#| Compare observation names and care, and compare values exactly when cared about. |#
(define (view-agrees? actual expected)
  (unless (host-equal? (sort (hash-keys actual) string<?) (sort (hash-keys expected) string<?))
    (error 'prove-leaf "observation schema mismatch"))
  (for/fold ([ok #t]) ([(name x) actual])
    (define y (hash-ref expected name))
    (&& ok (equal? (observation-care x) (observation-care y))
        (=> (observation-care x) (equal? (observation-value x) (observation-value y))))))

#| Compare a next-state value with its concrete start; ignore only unused sequence slots. |#
(define (at-start? value type start)
  (match type
    [(list "bool") (equal? value start)]
    [(list "bits" w) (bveq value (bv start w))]
    [(list "seq" _ element)
     (define n (sequence-value-count value))
     (&& (bveq n (bv (length start) (type-of n)))
         (for/fold ([ok #t]) ([slot (sequence-value-slots value)] [word start])
           (&& ok (at-start? slot element word))))]))

#| Every permitted reset must establish the start and relation from arbitrary old RTL state.
   Check the non-reset domain separately so a reset-only contract cannot pass preservation. |#
(define (check-synchronous! model spec old-domain related-old related-next common #:allowed-inputs [allowed #t])
  (define reset (hash-ref (edge-inputs spec) "reset"))
  (unless (boolean? reset) (error 'refinement "expected Boolean synchronous reset"))
  (define next (edge-next spec))
  (define start (for/fold ([ok #t]) ([(k type) (hash-ref model "state")])
                  (&& ok (at-start? (hash-ref next k) type (hash-ref (hash-ref model "initial") k)))))
  (define legal (&& old-domain (edge-legal spec) allowed))
  (define goals (list* (cons 'successor related-next) (cons 'legal-next (spec-state-legal? next)) common))
  (check-phase 'reset (&& legal reset) (cons (cons 'initial start) goals))
  (check-phase 'preservation (&& legal (! reset) related-old) goals))

#| Take the snapshot of the definition being certified. The binding supplies trusted physical
   observation care and event decoding and, for synchronous leaves, an abstraction relation. |#
(define (prove-leaf definition spec-model prefixes observe #:relation [relation #f])
  (clean-vc!)
  (define protocol (leaf_protocol definition))
  (unless (if relation (equal? protocol "single-clock-reset") (equal? protocol "combinational"))
    (error 'prove-leaf "exactly the clocked profile requires a state relation"))
  (define snapshot (formal_snapshot definition))
  (define model (spec_snapshot spec-model))
  (define spec (symbolic-spec-edge model))
  (define inputs (edge-inputs spec))
  (define allowed (allowed-inputs? model inputs))
  (define layout (leaf_layout definition (prefixes definition)))
  (define packed (pack-pins (first layout) inputs))
  (define plan (and relation (prepare_transition_snapshot snapshot "clock")))
  (define old (and plan (symbolic_transition_state plan)))
  (define rtl (if plan (step_transition plan old packed) (combinational_sample snapshot packed)))
  (define ports (unpack-pins (second layout) (transition_step_outputs rtl)))
  (define-values (outputs events observations-defined)
    (call-with-values (lambda () (observe ports inputs))
      (case-lambda [(outs evs) (values outs evs #t)] [(outs evs ok) (values outs evs ok)])))
  ;; Even a mistaken observer must not be able to relabel a cared physical output's value.
  (define physical (for/hash ([(key field) outputs])
                     (define bits (hash-ref ports key))
                     (define v (if (boolean? (observation-value field)) (bveq bits (bv 1 1)) bits))
                     (values key (observation (observation-care field) v))))
  (define common
    (list (cons 'rtl-domain (transition_step_validity rtl)) (cons 'defined (&& observations-defined (edge-defined spec)))
          (cons 'outputs (view-agrees? outputs (edge-outputs spec)))
          (cons 'physical-pins (view-agrees? physical (edge-outputs spec)))
          (cons 'transfers (view-agrees? events (edge-events spec)))))
  (cond
    [plan
     (check-synchronous! model spec #t (relation old (edge-state spec))
                         (relation (transition_step_state rtl) (edge-next spec)) common #:allowed-inputs allowed)]
    [else
     (unless (zero? (hash-count (edge-state spec))) (error 'prove-leaf "expected a stateless model"))
     (check-phase 'combinational allowed
                  (cons (cons 'domain (edge-legal spec)) common))])
  (refinement-result definition model protocol layout))

#| Induct directly over a clocked implementation and an independent exchange monitor.
   Admission reads the actual output pins, never outputs predicted by the consumer spec.
   All enabled assertions and partial-operation domains remain conclusions. |#
(define (check-rtl-exchange! definition layout signature monitor sample relation checks environment sites signature-of
                             #:discharge [requirements (hash)])
  (match-define (list root input-types output-types) signature)
  (define defs (for/hash ([(k s) sites])
                 (when (guarded-site? s) (error 'exchange "a child with current-edge premises requires a combinational supplier"))
                 (values k (monitor-site-definition s))))
  (define plan (prepare_transition_snapshot (if (zero? (hash-count defs)) (formal_snapshot definition)
                                                (cut_snapshot definition defs)) "clock"))
  (define old (symbolic_transition_state plan))
  (define inputs (fresh-fields input-types))
  (define opened (for/hash ([(k d) defs]) (values k (fresh-fields (third (signature-of d))))))
  (define packed (for*/fold ([h (pack-pins (first layout) inputs)]) ([(k s) sites]
                   [(pin v) (pack-pins (second (monitor-site-layout s)) (hash-ref opened k))])
                   (hash-set h (format "@~a.~a" k pin) v)))
  (define rtl (step_transition plan old packed))
  (define pins (unpack-pins (second layout) (transition_step_outputs rtl)))
  #| Convert a single physical bit only when the spec expects a logical Boolean. |#
  (define (typed v sort)
    (if (host-equal? sort '("bool"))
        (begin (unless ((bitvector 1) v) (error 'exchange "expected one physical bit")) (bveq v (bv 1 1))) v))
  (define public-outputs (for/hash ([(k sort) output-types]) (values k (typed (hash-ref pins k) sort))))
  ;; Qualify proof-only observations by the checked occurrence. Child inputs
  ;; are actual parent drivers; child outputs are the very same open nets
  ;; constrained by that occurrence's independently certified contract.
  (define connected
    (for/hash ([(k s) sites])
      (define il (first (monitor-site-layout s)))
      (define raw (unpack-pins il (for/hash ([p (hash-keys il)])
                                    (values p (hash-ref (transition_step_outputs rtl) (format "@~a.~a" k p))))))
      (values k (for/hash ([(p sort) (second (signature-of (monitor-site-definition s)))])
                  (values p (typed (hash-ref raw p) sort))))))
  (define outputs
    (for*/fold ([all public-outputs]) ([k (hash-keys sites)] [side (list (hash-ref connected k) (hash-ref opened k))]
                                       [(pin v) side])
      (define path (format "@~a.~a" k pin))
      (when (hash-has-key? all path) (error 'exchange "ambiguous witness: ~a" path))
      (hash-set all path v)))
  #| Resolve only the private register hints declared by this implementation's own spec. |#
  (define (regs state)
    (for*/hash ([model (list relation checks)] [(k sort) (hash-ref model "inputs")]
                #:when (string-prefix? k "local."))
      (define name (substring k 6))
      (values name (typed (hash-ref state (string-append root "." name)) sort))))
  (define abstract (symbolic-spec-state monitor))
  (define-values (env init) (if environment (environment inputs outputs abstract) (values #f #f)))
  (define required-edges (make-hash))
  (define conditional-verdicts (make-hash))
  (define unconditional #t)
  (define-values (domain prior later initial)
    (for/fold ([dom #t] [prior (hash)] [later (hash)] [initial (hash)]) ([(k s) sites])
      (define ci (hash-ref connected k))
      (define-values (legal a pre b post c) ((monitor-site-advance s) ci (hash-ref opened k) inputs outputs))
      (when (hash-has-key? requirements k)
        (define-values (e initial) ((hash-ref requirements k) ci (hash-ref opened k) a))
        (hash-set! required-edges k (cons e initial)))
      ;; An independently sealed, premise-free sibling already holds for arbitrary
      ;; inputs, including feedback from a currently unadmitted consumer.
      (if (hash-has-key? requirements k) (hash-set! conditional-verdicts k legal)
          (set! unconditional (&& unconditional legal)))
      (unless (and (host-equal? pre #t) (host-equal? post #t)) (error 'exchange "expected a sealed public history"))
      (values (&& dom legal) (join-history prior a) (join-history later b) (join-history initial c))))
  (define-values (batch ok) (sample inputs outputs))
  (define before (regs old))
  (define after (regs (transition_step_state rtl)))
  #| Keep the parent's external premise and each child's pin-sampled premise in distinct namespaces. |#
  (define (required parent extract)
    (for*/fold ([h (or parent (hash))]) ([(site pair) required-edges] [(name value) (extract pair)])
      (hash-set h (string-append site "." name) value)))
  (define req-old (required (and env (edge-state env)) (lambda (p) (edge-state (car p)))))
  (define req-next (required (and env (edge-next env)) (lambda (p) (edge-next (car p)))))
  (define req-init (required init cdr))
  (define step (spec-edge-at monitor abstract batch))
  (define pre (hint-edge relation prior before #:required req-old #:abstract abstract))
  (define post (hint-edge relation later after #:required req-next #:abstract (edge-next step)))
  ;; These queries deliberately exclude 'domain': no child may use its own
  ;; current-edge guarantee (or another unresolved guarantee) to justify its premise.
  (unless (hash-empty? required-edges)
    (define legal (&& unconditional (spec-state-legal? abstract) (spec-state-legal? req-old) (spec-state-legal? prior)))
    (define goals (for/list ([(site p) required-edges]) (cons site (monitor-allowed? (car p)))))
    (define reset (hash-ref inputs "reset"))
    (admit-exchanges! 'child-premise-reset (&& reset legal) goals conditional-verdicts)
    (admit-exchanges! 'child-premise-step (&& (! reset) legal (monitor-allowed? env)
                                              (projection-related? pre #t abstract)) goals conditional-verdicts))
  (define side (hint-edge checks prior before inputs outputs batch #:required req-old #:abstract abstract))
  (check-monitor-edge! check-phase monitor batch (hash-ref inputs "reset") domain pre post
    (hint-edge relation initial after #:required req-init #:abstract (spec-initial-state monitor))
    (cons (cons 'sampler ok)
          (for/list ([o (transition_step_obligations rtl)])
            (cons (hash-ref o "label" "rtl-domain") (hash-ref o "condition"))))
    #:side side #:require-edge env #:require-initial init #:old abstract #:step step
    #:abstract-fields (for/list ([k (hash-keys abstract)]
                                 #:when (ormap (lambda (h) (hash-has-key? (hash-ref h "inputs") (string-append "abstract." k)))
                                               (list relation checks))) k)
    #:reset-projection (hint-edge relation later after #:required req-next #:abstract (spec-initial-state monitor))))

#| Histories are occurrence-qualified; duplicate names at a sealed cut are invalid. |#
(define (join-history a b)
  (for/fold ([h a]) ([(k v) b])
    (when (hash-has-key? h k) (error 'exchange "duplicate child history: ~a" k))
    (hash-set h k v)))

#| Match the certified specialization and protocol. Only an issuer retaining pin premises may weaken a conditional proof. |#
(define (certified-cycle-model cycle definition layout [retain? #f] [protocol "single-clock-reset"])
  (unless (and (refinement-result? cycle) (host-eq? definition (refinement-result-definition cycle))
               (host-equal? layout (refinement-result-layout cycle))
               (host-equal? (refinement-result-protocol cycle) protocol))
    (error 'cycle-view "expected cycle evidence for this exact definition and member layout"))
  (define model (refinement-result-model cycle))
  (unless (or retain? (zero? (hash-count (hash-ref model "assumptions"))))
    (error 'cycle-view "conditional cycle evidence cannot export an unconditional transaction contract"))
  model)

#| Prove a public monitor using only certified cycle state and public pre-edge pins. Both
   issuers keep the checked sampler with the evidence; this low-level check issues none. |#
(define (check-cycle-monitor! cycle definition layout monitor-model relation ins outs sample #:retain-premises? [retain? #f])
  (define protocol (if retain? (leaf_protocol definition) "single-clock-reset"))
  (define model (certified-cycle-model cycle definition layout retain? protocol))
  (define monitor (spec_snapshot monitor-model))
  (unless (zero? (hash-count (hash-ref monitor "assumptions"))) (error 'cycle-view "conditional monitor"))
  (define adjacent? (host-eq? relation 'adjacent-samples))
  (when (and adjacent? (or (not (host-equal? protocol "single-clock-reset"))
                           (positive? (hash-count (hash-ref model "assumptions")))))
    (error 'cycle-view "adjacent samples require unconditional clocked cycle evidence"))
  (define projection (and (not adjacent?) (monitor_projection monitor-model relation)))
  (for ([names (list ins outs)] [direction layout])
    (define members (map car (append* (hash-values direction))))
    (for ([name names])
      (unless (member name members) (error 'cycle-view "unknown pin or wrong direction: ~a" name))))
  (define sources (if projection (hash-ref projection "inputs") (hash)))
  (for ([(name sort) sources])
    (unless (host-equal? sort (hash-ref (hash-ref model "state") name #f))
      (error 'cycle-view "missing or mistyped cycle state: ~a" name)))
  #| Re-evaluate the same IR over old, next and initial cycle state, never monitor or RTL state. |#
  (define (project state)
    (spec-edge-at projection (hash) (for/hash ([k (hash-keys sources)]) (values k (hash-ref state k)))))
  #| Each sample sees one physical value per output, fresh outside care and shared by every read. |#
  (define (read-edge e)
    (define inputs (edge-inputs e))
    (define-values (outputs pins-ok)
      (for/fold ([pins (hash)] [ok #t]) ([k (remove-duplicates outs)])
        (unless (hash-has-key? (edge-outputs e) k)
          (error 'cycle-view "cycle evidence does not cover output ~a" k))
        (define-values (v defined) (spec-pin-at model k (edge-state e) inputs))
        (values (hash-set pins k v) (&& ok defined))))
    (define-values (batch ok) (sample (for/hash ([k ins]) (values k (hash-ref inputs k))) outputs))
    (values batch ok pins-ok))
  (define e (symbolic-spec-edge model))
  (define inputs (edge-inputs e))
  (define-values (batch sampler-ok pins-ok) (read-edge e))
  (define domain (&& (edge-legal e) (allowed-inputs? model inputs)))
  (define obligations (list (cons 'sampler-domain sampler-ok)
                            (cons 'defined (&& (edge-defined e) pins-ok (spec-state-legal? (edge-next e))))))
  (cond
    [adjacent?
     ;; Reset is the base. For induction, the earlier edge has already passed;
     ;; rejected batches hold monitor history and are not reachable predecessors.
     (define old (symbolic-spec-state monitor))
     (define first (spec-edge-at monitor old batch))
     (define legal (&& domain (spec-state-legal? old)))
     (define initial (spec-initial-state monitor))
     #| Check each named guarantee with its care bit on the sampled edge. |#
     (define (verdicts step)
       (for/list ([(name obs) (edge-outputs step)])
         (unless (boolean? (observation-value obs)) (error 'cycle-view "expected Boolean verdict: ~a" name))
         (cons name (&& (observation-care obs) (observation-value obs)))))
     (check-phase 'adjacent-first legal
       (cons (cons 'next-defined (&& (edge-defined first) (spec-state-legal? (edge-next first)))) obligations))
     (check-phase 'adjacent-reset (&& legal (hash-ref inputs "reset"))
       (append (list (cons 'reset-allowed (monitor-allowed? first))
                     (cons 'initial (for/fold ([ok #t]) ([(k v) initial])
                                      (&& ok (equivalent-value? v (hash-ref (edge-next first) k))))))
               (verdicts first)))
     (define later (spec-edge-at model (edge-next e) (fresh-fields (hash-ref model "inputs"))))
     (define-values (b ok p) (read-edge later))
     (define second (spec-edge-at monitor (edge-next first) b))
     (check-phase 'adjacent-pair (&& legal (monitor-allowed? first))
       (cons (cons 'defined (&& ok p (edge-legal later) (edge-defined later) (monitor-allowed? second)))
             (verdicts second)))]
    [(host-equal? protocol "combinational")
     (unless (and (zero? (hash-count (hash-ref monitor "state"))) (zero? (hash-count (hash-ref projection "events"))))
       (error 'cycle-view "a clockless monitor must be stateless with no projection invariants"))
     (define step (spec-edge-at monitor (hash) batch))
     (check-phase 'cycle-view-combinational domain
       (append obligations (monitor-goals step)))]
    [else
     (check-monitor-edge! (lambda (phase premise goals) (check-phase (format "cycle-view-~a" phase) premise goals))
                          monitor batch (hash-ref inputs "reset") domain
                          (project (edge-state e)) (project (edge-next e)) (project (spec-initial-state model))
                          obligations)])
  (hash-ref model "assumptions"))

#| Sample both sides of an exact one-child RTL boundary. Child outputs are arbitrary;
   execute and prove defined only the parent wiring and registers. Issues no evidence. |#
(define (symbolic-wrapper-cut top layout bool site expected child-layout visible)
  (define-values (inputs outputs edges pins _unrestricted)
    (open-monitor-sites top layout bool (hash site (monitor-site expected child-layout visible #f)) check-phase))
  (match-define (list ci co) (hash-ref pins site))
  (values inputs outputs edges ci co))
