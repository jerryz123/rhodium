#lang rosette
#| Certifies RSPECL transaction monitors from proved cycle specs or occurrence-indexed child contracts. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [eq? same?] [equal? same-schema?])
         "rtl-boundary.rhm" "../rhodium/formal/spec-engine.rkt"
         (only-in "../rhodium/formal/refinement.rkt" check-cycle-monitor! check-refinement-phase! check-rtl-exchange!
                  check-batch-total! symbolic-wrapper-cut exn:fail:counterexample?)
         "../rhodium/formal/transaction-induction.rkt"
         (only-in "../rhodium/formal/spec.rhm" spec_snapshot input_premise_snapshot monitor_projection)
         (only-in "../rhodium/formal/wiring.rhm" leaf_protocol)
         (only-in "../rhodium/formal/port-types.rhm" leaf_layout)
         (only-in "../rhodium/frontend/layers/bool.rhm" Bool))
(provide prove-transaction derive-transaction project-transaction prove-forwarded-transaction transaction-for? transaction-input-premises
         transaction-step transaction-cut sample-transaction fresh-transaction-events
         (rename-out [observation event-value] [observation-care event-present] [observation-value event-data]))

(provide exn:fail:binding? exn:fail:binding-reason)
(struct exn:fail:binding exn:fail (reason))

#| Identify a rejected public contract or supplier without matching diagnostic text. |#
(define (binding-error reason site message)
  (raise (exn:fail:binding (format "transaction: ~a: ~a" message site)
                           (current-continuation-marks) (format "~a/~a" reason site))))

;; Run-local evidence, constructed only at the end of the induction. Identity includes the
;; exact contract, not merely a family name or an equivalent-looking physical interface.
(struct seal (top layout view sampler monitor ins outs premises requirement shared? cycle protocols))
(struct timing (cycle premises))
(struct input-requirement (monitor sampler ins outs parts))

;; Only the design runner pairs the two independent proofs. A monitor projection or
;; a transaction proof alone carries no evidence about the timing of output pins.
(module+ cycle-evidence
  (provide with-cycle timing certify-protocols child-cycle prove-paired-transaction region-site region-result)
  #| Shared exchanges have already proved common initialization and successor agreement.
     Admission can read the old history, never a verdict from the same edge. |#
  (define (region-site site definition spec proof)
    (unless (and (seal? proof) (same? definition (seal-top proof)) (hash-empty? (seal-premises proof)))
      (error 'region "expected a matching seal without cycle assumptions at ~a" site))
    (define req (seal-requirement proof))
    (define shared? (seal-shared? proof))
    (when (and req (not shared?) (or (pair? (input-requirement-outs req))
                       (not (hash-empty? (hash-ref (input-requirement-monitor req) "state")))))
      (error 'region "expected a stateless input requirement or shared exchange at ~a" site))
    (values (sealed-site site (spec definition #:transaction_view #t) proof #f #t)
            (and req (input-history-at req shared? site))))
  #| Return a fresh seal after both independent proof obligations have succeeded. |#
  (define (with-cycle evidence proof)
    (struct-copy seal evidence [cycle proof])))

#| Require timing evidence even when a supplied monitor exactly matches the public view. |#
(define (child-cycle evidence site)
  (cond [(timing? evidence) (timing-cycle evidence)]
        [(and (seal? evidence) (seal-cycle evidence)) (seal-cycle evidence)]
        [else (error 'prove-design "missing certified cycle model for child ~a" site)]))

;; An opaque cursor names the seal as well as its monitor and requester histories.
;; Structural equality lets a client find a fixed point without reading those histories.
(struct pin-cursor (owner state requirement) #:methods gen:equal+hash
  [(define (equal-proc a b recur)
     (and (same? (pin-cursor-owner a) (pin-cursor-owner b))
          (recur (pin-cursor-state a) (pin-cursor-state b))
          (recur (pin-cursor-requirement a) (pin-cursor-requirement b))))
   (define (hash-proc a recur) (recur (cons (pin-cursor-state a) (pin-cursor-requirement a))))
   (define (hash2-proc a recur) (recur (cons (pin-cursor-requirement a) (pin-cursor-state a))))])
(provide transaction-pin-machine proof-conditions)

;; Theorems report their obligations but cannot be passed as child seals.
(struct region-result (conditions))

#| Report outstanding input obligations without exporting a seal's private fields or its constructor. |#
(define (proof-conditions evidence)
  (cond
    [(region-result? evidence) (region-result-conditions evidence)]
    [(timing? evidence) (sort (hash-keys (timing-premises evidence)) string<?)]
    [(seal? evidence)
     (define req (seal-requirement evidence))
     (define labels
       (and req (remove "allowed" (hash-keys (hash-ref (input-requirement-monitor req) "outputs")))))
     (append (sort (hash-keys (seal-premises evidence)) string<?)
             (cond [(not labels) '()]
                   [(null? labels) '("requirement:allowed")]
                   [else (for/list ([label (sort labels string<?)]) (string-append "requirement:" label))]))]
    [else '()]))

#| Open a sealed trace at reset for this exact implementation and view. Return the premise
   separately from all possible transitions; a client must establish it before relying on any
   verdict. No private RTL pin or resolution program is available through this interface. |#
(define (transaction-pin-machine evidence top view)
  (check-view evidence view #:at-cut? #t)
  (unless (and (same? top (seal-top evidence)) (hash-empty? (seal-premises evidence)))
    (error 'transaction-pin-machine "expected this occurrence and no undischarged current-input premises"))
  (define model (seal-monitor evidence))
  (define req (seal-requirement evidence))
  (define choices
    (for/fold ([rows (list (hash))]) ([k (hash-keys (choice-sorts model))])
      (for*/list ([r rows] [v '(#t #f)]) (hash-set r k v))))
  (define separate? (and req (not (seal-shared? evidence))))
  (values (pin-cursor evidence (spec-initial-state model) (and separate? (spec-initial-state (input-requirement-monitor req))))
          (lambda (cursor i o)
            (unless (and (pin-cursor? cursor) (same? evidence (pin-cursor-owner cursor)))
              (error 'transaction-pin-machine "history belongs to a different seal"))
            (define env (and req (spec-edge-at (input-requirement-monitor req)
                                               (if separate? (pin-cursor-requirement cursor) (pin-cursor-state cursor))
                                               (sample-required req i o))))
            (define batch (sample (seal-sampler evidence) (seal-ins evidence) (seal-outs evidence) i o))
            (values (or (not req) (monitor-allowed? env))
                    (for/list ([row choices])
                      (define edge (spec-edge-at model (pin-cursor-state cursor)
                                      (for/fold ([b batch]) ([(k v) row]) (hash-set b k v))))
                      (cons (monitor-allowed? edge) (pin-cursor evidence (edge-next edge) (and separate? (edge-next env)))))))))

#| Event-only use cannot discharge a current-input predicate or a history requirement. |#
(define (unrestricted? s) (and (zero? (hash-count (seal-premises s))) (not (seal-requirement s))))

#| Match both the physical definition and the expected public specification. |#
(define (transaction-for? evidence top view)
  (and (seal? evidence) (unrestricted? evidence)
       (same? top (seal-top evidence)) (same? view (seal-view evidence))
       (same-schema? (leaf_layout top (interface_prefixes top)) (seal-layout evidence))))

#| Require the same contract when using a seal, including for a theorem-only consumer. |#
(define (check-view evidence view #:at-cut? [at-cut? #f])
  (unless (and (seal? evidence) (same? (seal-view evidence) view))
    (error 'transaction "expected certified evidence for this transaction view"))
  (unless (or at-cut? (unrestricted? evidence))
    (error 'transaction "conditional transaction evidence requires discharge on RTL input pins")))

#| Inspect the certified current-input predicates, without authorizing event-only use. |#
(define (transaction-input-premises evidence view)
  (check-view evidence view #:at-cut? #t)
  (seal-premises evidence))

#| Take a single dense sample from the actual directional pin drivers. |#
(define (sample snapshot ins outs inputs outputs)
  (define pins (for/fold ([pins (for/hash ([k ins]) (values k (hash-ref inputs k)))])
                         ([k outs]) (hash-set pins k (hash-ref outputs k))))
  (for/hash ([(k obs) (edge-outputs (spec-edge-at snapshot (hash) pins))])
    (values k (observation-value obs))))

#| Allocate events for an arbitrary edge of this view without assuming they can co-occur. |#
(define (fresh-transaction-events view)
  (define-values (sampler _monitor _ins _outs) (transaction_parts view))
  (fresh-event-sample (spec_snapshot sampler)))

#| Sample the certified directional pins into the same event values accepted by transaction-step. |#
(define (sample-transaction evidence view inputs outputs)
  (check-view evidence view)
  (define pins (for/fold ([p (for/hash ([k (seal-ins evidence)]) (values k (hash-ref inputs k)))])
                         ([k (seal-outs evidence)]) (hash-set p k (hash-ref outputs k))))
  (define snapshot (seal-sampler evidence))
  (checked-event-sample snapshot (edge-events (spec-edge-at snapshot (hash) pins))))

#| Execute the sealed monitor; the caller may use the successor only under the returned verdict. |#
(define (transaction-step evidence view old events)
  (check-view evidence view)
  (advance-monitor evidence old (monitor-event-inputs (seal-monitor evidence)
                                   (checked-event-sample (seal-sampler evidence) events))))

#| Internal use requires either an unconditional seal or an already discharged occurrence. |#
(define (advance-monitor evidence old batch)
  (define model (seal-monitor evidence))
  (define choices (fresh-fields (choice-sorts model)))
  (define e (spec-edge-at model old (for/fold ([args batch]) ([(k v) choices]) (hash-set args k v))))
  (values (monitor-allowed? e) (edge-next e)))

#| Choices belong to the transition relation, never to the physical interface. |#
(define (choice-sorts model)
  (for/hash ([(k t) (hash-ref model "inputs")] #:when (string-prefix? k "choice:")) (values k t)))

#| Bind the proved implementation at the actual parent occurrence before sampling its pins. |#
(define (transaction-cut top site evidence view)
  (check-view evidence view)
  (define layout (seal-layout evidence))
  (define-values (ins outs edges ci co)
    (symbolic-wrapper-cut top (leaf_layout top (interface_prefixes top)) Bool site
                          (seal-top evidence) layout (seal-outs evidence)))
  (values ins outs edges (sample-transaction evidence view ci co)))

#| Check the schema concretely and compare symbolic batch fields without equating sequence padding. |#
(define (batch-goals outside inside)
  (unless (same-schema? (sort (hash-keys outside) string<?) (sort (hash-keys inside) string<?))
    (error 'transaction "forwarded batch schema mismatch"))
  (for/list ([field (sort (hash-keys outside) string<?)])
    (cons field (equivalent-value? (hash-ref outside field) (hash-ref inside field)))))

#| Namespace the public state of each occurrence; a repeated definition does not share history. |#
(define (history-fields site state)
  (for/hash ([(k v) state]) (values (string-append "history." site "." k) v)))

#| Sample and advance the sealed monitor on its actual pins. For a forwarded batch,
   verify its equality on arbitrary connected pins before assuming any child verdict. |#
(define (sealed-site site expected child forward? [linked? #f])
  (cond [(shared_expectation expected)
         (unless (and (seal? child) (unrestricted? child))
           (error 'transaction "shared child contract requires unconditional evidence: ~a" site))
         (unless (matches_shared_contract expected (seal-top child) (seal-view child)
                                         (seal-sampler child) (seal-monitor child))
           (binding-error 'contract site "expected certified evidence for the exact public contract"))]
        [else (check-view child expected #:at-cut? #t)])
  (when (and (seal-requirement child) (not linked?))
    (error 'transaction "missing temporal supplier for ~a" site))
  #| Sample one independent edge; no cycle-level ready/valid or private RTL enters the cut. |#
  (define (advance ci co inputs outputs)
    (define inside (sample (seal-sampler child) (seal-ins child) (seal-outs child) ci co))
    (when forward?
      (define outside (sample (seal-sampler child) (seal-ins child) (seal-outs child) inputs outputs))
      (check-refinement-phase! 'child-wiring #t
                               (list (cons 'forwarded-batch (andmap cdr (batch-goals outside inside))))))
    (define model (seal-monitor child))
    (define old (symbolic-spec-state model))
    (define-values (domain next) (advance-monitor child old inside))
    (values domain (history-fields site old) #t (history-fields site next) #t
            (history-fields site (spec-initial-state model))))
  (define visible (remove-duplicates (append (seal-outs child) (append-map seal-outs (seal-protocols child))
                        (if (seal-requirement child) (input-requirement-outs (seal-requirement child)) '()))))
  (if (zero? (hash-count (seal-premises child)))
      (monitor-site (seal-top child) (seal-layout child) visible advance)
      (guarded-site (seal-top child) (seal-layout child) visible advance (seal-premises child))))

#| Only these issuers supply the proof procedure. Always seal exactly the monitor and dense
   public sampler used in the successful proof, irrespective of where its evidence came from. |#
(define (certify-view top view prove! #:requirement [req #f] #:resolved? [resolved? #f])
  (define-values (_ model ins outs) (transaction_parts view))
  (define monitor (spec_snapshot model))
  (define sampler (spec_snapshot (event_projection_model view)))
  (unless (zero? (hash-count (hash-ref monitor "assumptions"))) (error 'refinement "conditional monitor"))
  (check-batch-total! sampler)
  (when (shared_history view) (check-shared-history! req monitor sampler))
  (define layout (leaf_layout top (interface_prefixes top)))
  (when (ormap (lambda (key) (string-prefix? key "@")) (append ins outs))
    (error 'transaction "public transaction samplers may not depend on private witnesses"))
  (unless (or resolved? (hash-empty? (choice-sorts monitor))) (error 'transaction "abstract choices require a checked resolution"))
  (define premises (prove! model monitor layout ins outs (lambda (i o) (values (sample sampler ins outs i o) #t))))
  (seal top layout view sampler monitor ins outs premises req (and req (shared_history view)) #f '()))

#| Attach only proved consequences, never the frontend's proposed monitors. An explicit
   projection is checked on the public seal; otherwise use independent certified cycle pins. |#
(define (certify-protocols evidence)
  (cond
    [(or (not (seal? evidence)) (null? (protocol_views (seal-view evidence)))) evidence]
    [else
     (define top (seal-top evidence))
     (define proofs
       (for/list ([request (protocol_views (seal-view evidence))])
         (match-define (list target history) request)
         (if history
             (project-transaction top evidence target history)
             (derive-transaction (child-cycle evidence "protocol guarantee") top target 'adjacent-samples))))
     (struct-copy seal evidence [protocols proofs])]))

#| Derive a monitor from certified cycle behavior without opening RTL or dropping input premises. |#
(define derive-transaction
  (case-lambda
    [(cycle top spec)
     (define-values (view projection) (spec top #:cycle_derivation #t))
     (derive-transaction cycle top view projection)]
    [(cycle top view projection)
     (certify-view top view
       (lambda (model _monitor layout ins outs sample)
         (check-cycle-monitor! cycle top layout model projection ins outs sample #:retain-premises? #t #:sample-depth (sample_depth view))))]))

#| Prove monitor implication on fresh public pins of this exact specialization. No cycle model,
   RTL transition, child, or target guarantee restricts the source traces. Keep all source premises. |#
(define (project-transaction top source target history)
  (unless (and (seal? source) (same? top (seal-top source)))
    (error 'project-transaction "expected sealed source for the same RTL occurrence"))
  (define view (projection_target top target))
  (define-values (_ public _ins _outs) (transaction_parts (seal-view source)))
  (define source-model (seal-monitor source))
  (define sorts (hash-ref (seal-sampler source) "inputs"))
  (define clocked? (same-schema? (leaf_protocol top) "single-clock-reset"))
  (certify-view top view
    (lambda (target-model monitor _layout ins outs sample-target)
      ;; Restrict the new surface to already certified physical pins, in their original directions.
      (define target-sorts (hash-ref (spec_snapshot (event_projection_model view)) "inputs"))
      (for ([wanted (list ins outs)] [available (list (seal-ins source) (seal-outs source))])
        (for ([k wanted])
          (unless (and (member k available) (same-schema? (hash-ref target-sorts k) (hash-ref sorts k)))
            (error 'project-transaction "unknown or mistyped source pin: ~a" k))))
      (define projection (monitor_projection target-model (history public)))
      (for ([(k sort) (hash-ref projection "inputs")])
        (unless (same-schema? sort (hash-ref (hash-ref source-model "state") k #f))
          (error 'project-transaction "unknown or mistyped public source history: ~a" k)))
      #| Evaluate the checked relation on public history only, independently of all batch samples. |#
      (define (project state)
        (spec-edge-at projection (hash)
          (for/hash ([k (hash-keys (hash-ref projection "inputs"))]) (values k (hash-ref state k)))))
      (define pins (fresh-fields (if clocked? (hash-set sorts "reset" '("bool")) sorts)))
      (define inside (sample (seal-sampler source) (seal-ins source) (seal-outs source) pins pins))
      (define old (symbolic-spec-state source-model))
      (define-values (allowed next) (advance-monitor source old inside))
      (define-values (batch ok) (sample-target pins pins))
      (cond
        [clocked?
         (check-monitor-edge! (lambda (phase domain goals)
                                (check-refinement-phase! (format "project-~a" phase) domain goals))
           monitor batch (hash-ref pins "reset") allowed (project old) (project next)
           (project (spec-initial-state source-model)) (list (cons 'sampler ok)))]
        [else
         (unless (and (zero? (hash-count old)) (zero? (hash-count (hash-ref monitor "state")))
                      (zero? (hash-count (hash-ref projection "events"))))
           (error 'project-transaction "a clockless projection must be stateless"))
         (define step (spec-edge-at monitor (hash) batch))
         (check-refinement-phase! 'project-combinational allowed
           (cons (cons 'sampler ok) (monitor-goals step)))
         (check-monitor-covers! check-refinement-phase! allowed step)])
      (seal-premises source))
    #:requirement (seal-requirement source)))

#| Specialize the declaration on the actual top; consume only its checked current-input predicates. |#
(define (declared-premises top specification)
  (if specification (input_premise_snapshot (specification top)) (hash)))

#| Lift an identical public monitor across a wrapper. Discharge every input premise at the actual
   occurrence before using the child's theorem. Equal batches and identical initial/update rules
   imply identical histories by induction, without executing the child's cycle model. |#
(define (prove-forwarded-transaction top contract site child expected
                                     #:requires [required-view #f])
  ;; A bare view requests an unconditional proof. A bound declaration supplies exactly
  ;; its named input predicates; its cycle outputs, updates and relation are never used.
  (define-values (view premises)
    (if (procedure? contract)
        (values (contract top #:transaction_view #t) (declared-premises top contract))
        (values contract (hash))))
  (define req (and required-view (input-history-requirement required-view)))
  (define binding (sealed-site site expected child #f (and req #t)))
  (define child-req (seal-requirement child))
  (when (and req (or (pair? (input-requirement-outs req))
                     (and child-req (pair? (input-requirement-outs child-req)))))
    (error 'transaction "exchange requirements need a wired supplier, not input-only forwarding"))
  (when (and req (not (and child-req (same-schema? (input-requirement-monitor req)
                                                   (input-requirement-monitor child-req)))))
    (error 'transaction "expected matching temporal input monitors for forwarding"))
  #| Identical input monitors start together. Equal batches on every open edge keep their
     histories equal, so the external assumption suffices without assuming a child verdict. |#
  (define (check-required-wiring external pins)
    (when req
      (check-refinement-phase! 'forward-requirement #t
        (batch-goals (sample-required req external) (sample-required child-req (first (hash-ref pins site)))))))
  (certify-view top view
    (lambda (_model monitor layout _ins _outs sample-parent)
      (unless (hash-empty? (hash-ref monitor "events"))
        (error 'transaction "forwarding safety does not establish parent cover feasibility"))
      (unless (same-schema? monitor (seal-monitor child)) (error 'transaction "expected identical public monitor"))
      (define-values (inputs outputs _edges pins allowed)
        (open-monitor-sites top layout Bool (hash site binding) check-refinement-phase!
                            #:parent-premises premises #:check-links check-required-wiring))
      (match-define (list ci co) (hash-ref pins site))
      (define inside (sample (seal-sampler child) (seal-ins child) (seal-outs child) ci co))
      (define-values (outside ok) (sample-parent inputs outputs))
      (check-refinement-phase! 'forward allowed (cons (cons 'sampler ok) (batch-goals outside inside)))
      premises)
    #:requirement req))

#| Ordinary assumptions sample inputs only. An explicit exchange can additionally
   sample actual outputs and must be discharged by a separate unconditional supplier. |#
(define (input-history-requirement declaration)
  (define exchange? (match declaration [(list "exchange" _) #t] [_ #f]))
  (define view (if exchange? (second declaration) declaration))
  (define-values (_ model ins outs) (transaction_parts view))
  (when (ormap (lambda (key) (string-prefix? key "@")) (append ins outs))
    (error 'transaction "an environment requirement may not depend on a private witness"))
  (unless (or exchange? (null? outs)) (error 'transaction "expected an input-only history requirement"))
  (when (and exchange? (null? outs)) (error 'transaction "expected an exchange with an output pin"))
  (define sampler (spec_snapshot (event_projection_model view)))
  (define monitor (spec_snapshot model))
  (unless (hash-empty? (hash-ref monitor "events"))
    (error 'transaction "a requirement cannot impose coverage"))
  (unless (hash-empty? (choice-sorts monitor))
    (error 'transaction "environment requirements cannot choose a history"))
  (unless (zero? (hash-count (hash-ref monitor "assumptions"))) (error 'transaction "conditional input monitor"))
  (check-batch-total! sampler)
  (input-requirement monitor sampler ins outs
                     (map input-history-requirement (requirement_parts view))))

#| Sample a requirement using its certified pin directions, including exchange outputs if declared. |#
(define (sample-required req inputs [outputs (hash)])
  (sample (input-requirement-sampler req) (input-requirement-ins req) (input-requirement-outs req) inputs outputs))

#| Sharing is an induction lemma about the two executable views, not authority granted by a
   frontend flag. On a legal trace the independently judged edges must advance identically. |#
(define (check-shared-history! req monitor sampler)
  (unless req (error 'exchange "shared history requires its exchange premise"))
  (define premise (input-requirement-monitor req))
  (unless (and (same-schema? sampler (input-requirement-sampler req))
               (for/and ([k '("inputs" "state" "initial")])
                 (same-schema? (hash-ref monitor k) (hash-ref premise k))))
    (error 'exchange "shared history requires identical sampling, state and initial values"))
  (define old (symbolic-spec-state monitor))
  (define batch (fresh-fields (hash-ref monitor "inputs")))
  (define a (spec-edge-at premise old batch))
  (define g (spec-edge-at monitor old batch))
  (check-refinement-phase! 'shared-history (&& (monitor-allowed? a) (monitor-allowed? g))
    (for/list ([(k v) (edge-next a)]) (cons k (equivalent-value? v (hash-ref (edge-next g) k))))))

#| Sample the premise on open pins. Only a checked exchange may reuse the public pre-state;
   it never reads the public verdict or successor to decide admission. |#
(define ((input-history-at req shared? [site #f]) inputs outputs prior)
  (define monitor (input-requirement-monitor req))
  (define batch (sample-required req inputs outputs))
  (define old
    (cond [(not shared?) (symbolic-spec-state monitor)]
          [site (for/hash ([k (hash-keys (hash-ref monitor "state"))])
                  (values k (hash-ref prior (string-append "history." site "." k))))]
          [else prior]))
  (values (spec-edge-at monitor old batch) (spec-initial-state monitor)))

#| Match each independent requirement to one proved, unconditional protocol.
   Match on complete executable behavior first. A wire proof must then work for
   every assignment, not merely pick some supplier on each particular edge. |#
(define (temporal-link-checker links evidence)
  (define checks
    (for*/list ([(sink preferred) links]
                [req (in-value (seal-requirement (hash-ref evidence sink)))]
                [part (if (null? (input-requirement-parts req)) (list req) (input-requirement-parts req))])
      (define candidates
        (for*/list ([site (if preferred (list preferred) (sort (hash-keys evidence) string<?))]
                    #:unless (same-schema? sink site)
                    [producer (in-value (hash-ref evidence site))]
                    #:when (unrestricted? producer)
                    [p (cons producer (seal-protocols producer))]
                    #:when (and (unrestricted? p)
                                (same-schema? (seal-monitor p) (input-requirement-monitor part))))
          (cons site p)))
      (when (null? candidates)
        (binding-error 'supplier sink "expected unconditional matching temporal supplier"))
      (lambda (pins)
        (match-define (list ci co) (hash-ref pins sink))
        (define expected (sample-required part ci co))
        (let try ([remaining candidates])
          (match-define (cons site p) (car remaining))
          (match-define (list pi po) (hash-ref pins site))
          ;; Only a concrete wiring mismatch permits trying the next compatible
          ;; certificate. Never turn unknown, an ill-typed sample or a missing pin into success.
          (with-handlers ([exn:fail:counterexample?
                           (lambda (e) (if (pair? (cdr remaining)) (try (cdr remaining)) (raise e)))])
            (check-refinement-phase! 'history-link #t
              (batch-goals expected (sample (seal-sampler p) (seal-ins p) (seal-outs p) pi po))))))))
  (lambda (_external pins) (for ([check checks]) (check pins))))

#| Bind each sealed child monitor at its exact RTL occurrence and prove the parent projection
   by induction over independent child histories and the actual wiring. |#
(define (prove-transaction top view children #:child-site [implementation-site #f]
                           #:under [parent-spec #f] #:requires [required-view #f] #:suppliers [links (hash)]
                           #:resolve [resolver #f])
  (prove-paired-transaction top view children #:child-site implementation-site
                            #:under parent-spec #:requires required-view #:suppliers links
                            #:resolve resolver #:timing #f))

#| Only the runner supplies cycle adapters for a temporal parent. Reuse the RTL cut
   while keeping the public transaction checker independent of cycle hints. |#
(define (prove-paired-transaction top view children #:child-site [implementation-site #f]
                                  #:under parent-spec #:requires required-view #:suppliers links
                                  #:resolve resolver #:timing timing)
  (define premises (declared-premises top parent-spec))
  (match-define (list sites cuts relation checks forwarded) (refinement_parts view top implementation-site))
  (define single? (= 1 (length sites)))
  (when (and implementation-site (not single?)) (error 'refinement "site override requires one child"))
  ;; The single-seal shorthand requests forwarding; maps use the declared forwarded occurrences.
  (define single-evidence? (and single? (not (hash? children))))
  (define evidence (if single-evidence? (hash (car sites) children) children))
  (unless (and (hash? evidence) (same-schema? (sort (hash-keys evidence) string<?) (sort sites string<?)))
    (error 'refinement "expected evidence for each declared occurrence"))
  (when (and required-view (or (positive? (hash-count links)) parent-spec))
    (error 'transaction "cannot combine a local temporal requirement with supplier links or current-edge premises"))
  (define req (and required-view (input-history-requirement required-view)))
  (when (and implementation-site (positive? (hash-count links))) (error 'transaction "history links require named occurrences"))
  (for ([(sink source) links])
    (unless (and (hash-has-key? evidence sink) (seal-requirement (hash-ref evidence sink))
                 (hash-has-key? evidence source))
      (binding-error 'supplier sink "invalid supplier declaration")))
  ;; Conditional parents still discharge child premises by induction, using the
  ;; declared environment. Independent sibling links need no parent assumptions.
  (define suppliers
    (if req links
        (for/hash ([(site child) evidence] #:when (and (seal? child) (seal-requirement child)))
          (values site (hash-ref links site #f)))))
  (define check-links (temporal-link-checker suppliers evidence))
  ;; A conditional parent may prove a child's premise directly instead of forwarding
  ;; an identical sibling monitor. The exchange checker must discharge it on open pins.
  (define obligations
    (for/hash ([(site child) evidence] #:when (and req (seal? child) (seal-requirement child)))
      (values (or implementation-site site) (input-history-at (seal-requirement child) (seal-shared? child) site))))
  (define bindings
    (for/hash ([site (sort sites string<?)])
      (values (or implementation-site site)
              (sealed-site site (hash-ref cuts site) (hash-ref evidence site)
                           (or single-evidence? (member site forwarded))
                           (or (hash-has-key? suppliers site) (hash-has-key? obligations (or implementation-site site)))))))
  (define cut-timing
    (and timing
         (begin
           (unless req (error 'transaction "exchange timing requires a temporal contract"))
           (list (first timing) (second timing)
                 (for/hash ([(site child) evidence]) (values site (child-cycle child site)))))))
  (define proof #f)
  (define result
    (certify-view top view
      (lambda (_model monitor layout _ins _outs sample-parent)
        (define sorts (choice-sorts monitor))
        (unless (same-schema? (sort (hash-keys sorts) string<?)
                              (if resolver (sort (hash-keys (hash-ref resolver "outputs")) string<?) '()))
          (error 'transaction "resolve every abstract choice exactly once"))
        (when resolver (check-batch-total! resolver))
        #| Choose a concrete abstract transition only while proving the implementation.
           The seal retains neither the resolution program nor any of its private pins. |#
        (define (sample-proof i o)
          (define-values (batch ok) (sample-parent i o))
          (if resolver
              (let ([edge (spec-edge-at resolver (hash)
                            (for/hash ([k (hash-keys (hash-ref resolver "inputs"))])
                              (values k (hash-ref i k (lambda () (hash-ref o k))))))])
                (values (for/fold ([args batch]) ([(k obs) (edge-outputs edge)])
                          (unless (boolean? (observation-value obs)) (error 'transaction "expected a Boolean choice"))
                          (hash-set args k (observation-value obs))) (&& ok (edge-defined edge))))
              (values batch ok)))
        (if (or req (and (null? sites) (not parent-spec)
                         (equal? (leaf_protocol top) "single-clock-reset")))
            (set! proof
              (check-rtl-exchange! top layout (clocked_pin_schema top) monitor sample-proof relation checks
                                   (and req (input-history-at req (shared_history view))) bindings clocked_pin_schema
                                   #:discharge obligations #:timing cut-timing))
            (check-monitor-refinement! check-refinement-phase! top layout Bool bindings monitor sample-proof relation checks
                                       #:parent-premises premises
                                       #:check-links check-links))
        premises)
      #:requirement req #:resolved? (and resolver #t)))
  (if proof (struct-copy seal result [cycle proof]) result))
