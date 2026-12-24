#lang rosette
#| Certifies leaf and composed cycle models and checks transaction projections and pin exchanges. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [equal? host-equal?] [eq? host-eq?])
         "refinement-terms.rkt"
         (only-in rosette/solver/smt/z3 z3?)
         "engine.rkt" "spec-engine.rkt" "transaction-induction.rkt" (only-in "snapshot.rhm" formal_snapshot cut_snapshot)
         (only-in "spec.rhm" spec_snapshot composition_snapshot monitor_projection)
         (only-in "wiring.rhm" leaf_protocol leaf_layout bind_occurrences))
(provide prove-leaf prove-composition view-agrees? pack-pins unpack-pins)
(provide exn:fail:infeasible? exn:fail:infeasible-phase)
(provide exn:fail:counterexample? exn:fail:counterexample-obligation)
(provide exn:fail:counterexample-inputs)
(provide check-batch-total! check-cycle-monitor! (rename-out [check-phase check-refinement-phase!]))
(provide admit-exchanges! check-rtl-exchange! call-with-refinement-solver)
(provide symbolic-wrapper-cut)

;; Private constructors. These are live elaboration identities, not transferable certificates.
;; A conditional result carries its current-input premises in the exact model snapshot.
(struct refinement-result (definition model protocol layout source))

;; Ordinary induction starts at reset. Replacing the storage itself also
;; requires a related zero-filled power-on state, recursively at every cut.
(define checking-rsim-state? (make-parameter #f))
(module+ simulation
  (provide checking-rsim-state? certified-cycle-model))
;; Only a satisfiable violation gets a named counterexample. Unknown, errors and
;; infeasible premises cannot satisfy an expected-failure regression.
(struct exn:fail:infeasible exn:fail (phase) #:transparent)
(struct exn:fail:counterexample exn:fail (obligation inputs) #:transparent)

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

;; Bind the solver to this proof's call stack. Child threads and unrelated
;; Rosette queries must never see a live assertion stack from another proof.
(define refinement-query (make-continuation-mark-key))

#| Clone the configured Z3 solver on first use and release it on every exit.
   Only a phase-private session may keep its premise until shutdown. |#
(define (call-with-session run)
  (define session #f)
  #| Each Boolean pushes one formula. Integers are solve+ stack commands. |#
  (define (query claim #:retain? [retain? #f])
    (clean-vc!)
    (unless (boolean? claim) (raise-argument-error 'refinement "boolean?" claim))
    (unless session (set! session (solve+)))
    ;; Rosette shuts down a failed solve+ session itself. Preserve that error
    ;; instead of trying to shut down the invalidated session a second time.
    (with-handlers ([exn? (lambda (e) (set! session #f) (raise e))])
      (begin0 (session claim) (unless retain? (session 1)))))
  (dynamic-wind void (lambda () (run query))
                (lambda () (when session (session 'shutdown)))))

#| Share a warm solver across the certification and its recursive child proofs.
   Independent queries leave no assertions on this session's stack. |#
(define (call-with-refinement-solver run)
  (if (z3? (current-solver))
      (call-with-session (lambda (query) (with-continuation-mark refinement-query query (run))))
      (run)))

#| Standalone phase checks and other solver backends use ordinary Rosette queries. |#
(define (solve-claim claim)
  (define query (continuation-mark-set-first #f refinement-query))
  (cond [query (query claim)]
        [else
         (clean-vc!)
         (unless (boolean? claim) (raise-argument-error 'refinement "boolean?" claim))
         (solve (assert claim))]))

#| Keep abstraction local to one complete violation. Only UNSAT can discharge
   the goal. Obtain witnesses and diagnostics from the full-width query. |#
(define (solve-violation violation)
  (define compact (if (continuation-mark-set-first #f refinement-query)
                      (opaque-query violation) violation))
  (define answer (solve-claim compact))
  (if (or (host-eq? compact violation) (unsat? answer)) answer (solve-claim violation)))

#| Detect a shared input selector upstream of wide updates. Checking each
   polarity separately lets the solver simplify away the losing writer
   before comparing the successor. Never enumerate combinations of pins. |#
(define (writer-control model inputs)
  (define seen (make-hasheq))
  (define controls (make-hash))
  #| Only count different mux nodes selecting between two input payloads. |#
  (define (visit e)
    (unless (hash-ref seen e #f)
      (hash-set! seen e #t)
      (match e
        [(list "if" (list "bits" w) _ (list "input" _ k)
               (list "bits-slice" _ _ (list "input" _ a))
               (list "bits-slice" _ _ (list "input" _ b)))
         (when (and (>= w 32) (not (host-equal? a b)))
           (hash-update! controls k add1 0))]
        [_ (for-each visit (list-tail e 3))])))
  (for-each visit (hash-values (hash-ref model "updates")))
  (for/first ([k (in-list (sort (hash-keys controls) string<?))]
              #:when (and (>= (hash-ref controls k) 2) (constant? (hash-ref inputs k))))
    (hash-ref inputs k)))

#| Keep large monitor steps in a private session with a common premise.
   A clocked preservation batch can instead specialize one shared control.
   Use nonincremental solving for those two cases so Z3 eliminates equal
   pre-state words. Retry the original obligation to report exact witnesses. |#
(define (check-phase name premise goals #:inputs [inputs #f] #:split [split #f])
  (clean-vc!)
  (define pending (filter (lambda (goal) (not (host-eq? (cdr goal) #t))) goals))
  (cond
    [(and (>= (length pending) 32)
          (ormap (lambda (goal) (successor-part? (car goal))) pending)
          (continuation-mark-set-first #f refinement-query))
     (call-with-session
      (lambda (query)
        (define reduce (make-step-reducer premise))
        #| A reduced check can only prove a goal. Retry the exact claim on SAT or unknown. |#
        (define (violation claim key)
          (define-values (exact reduced) (reduce claim #:successor? (successor-part? key)))
          (define answer (query (! reduced)))
          (if (or (host-eq? reduced exact) (unsat? answer)) answer (query (! exact))))
        (check-goals name (query premise #:retain? #t) pending inputs
                     violation #:batch? #f)))]
    [else
     (check-goals name (if (host-eq? premise #t) (sat) (solve-claim premise)) pending inputs
                  (lambda (claim key)
                    (define bad (&& premise (! claim)))
                    (if (and (not key) (constant? split) (boolean? split)
                             (for/and ([value '(#t #f)])
                               (unsat? (solve (assert (evaluate bad (sat (hash split value))))))))
                        (unsat)
                        (solve-violation bad))) #:batch? #t)]))

#| Require a feasible domain and an unsatisfiable violation for every obligation.
   Both query strategies use the same ordered failure and witness reporting. |#
(define (check-goals name domain pending inputs violation #:batch? batch?)
  (when (unsat? domain)
    (raise (exn:fail:infeasible (format "refinement: ~a: infeasible domain" name)
                                (current-continuation-marks) (format "~a" name))))
  (unless (sat? domain) (error 'refinement "~a: unknown domain" name))
  ;; Every abstract violation must be UNSAT. Otherwise retry the exact
  ;; batch and preserve declaration order for failure labels and witnesses.
  (define proved-together?
    (and batch? (pair? pending)
         (or (and (continuation-mark-set-first #f refinement-query)
                  (let ([claims (packed-output-claims pending)])
                    (and claims (andmap (lambda (claim) (unsat? (violation claim #f))) claims))))
             (and (pair? (cdr pending)) (unsat? (violation (andmap cdr pending) #f))))))
  (for ([goal (if proved-together? '() pending)])
    (define answer (violation (cdr goal) (car goal)))
    (unless (unsat? answer)
      (define key (car goal))
      (define label (format "~a/~a" name (if (successor-part? key) 'successor key)))
      (define detail (if (successor-part? key) (format "~a: " (successor-part-description key)) ""))
      (unless (sat? answer) (error 'refinement "~a not proved: ~a~a" label detail answer))
      (define marks (current-continuation-marks))
      (cond
        [inputs
         (define full (complete-solution answer (symbolics (hash-values inputs))))
         (define sample (for/hash ([(k v) inputs])
                          (define x (evaluate v full))
                          (values k (if (bv? x) (bitvector->natural x) x))))
         (raise (exn:fail:counterexample (format "~a not proved: ~a~a" label detail sample) marks label sample))]
        [else (raise (exn:fail:counterexample (format "refinement: ~a not proved: ~a~a" label detail answer)
                                               marks label #f))]))))

#| Admit a conditional sibling only after independently proving its entire premise.
   Each round uses the same pins and old histories. Cyclic support cannot start a round. |#
(define (admit-exchanges! phase domain remaining verdicts)
  (unless (null? remaining)
    (check-phase phase domain '())
    ;; Check independent premises against the small domain first. In particular,
    ;; one queue's payload history need not enter its sibling's credit query.
    (define-values (proved pending)
      (partition (lambda (g) (unsat? (solve-claim (&& domain (! (cdr g)))))) remaining))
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
  (test-case "packed decisions cannot assume a grant or hide a successor failure"
    (define-symbolic* word (bitvector 32))
    (define bits (for/list ([i (in-range 32)]) (bveq (extract i i word) (bv 1 1))))
    #| Vary the last prediction while exposing the earlier bits as reusable decisions. |#
    (define (pins last-bit)
      (define predictions (append (take bits 31) (list last-bit)))
      (cons 'physical-pins
            (bveq word (apply concat (for/list ([b (reverse predictions)]) (if b (bv 1 1) (bv 0 1)))))))
    (define good (pins (last bits)))
    (define bad (pins (! (last bits))))
    (define conditional (pins (&& (first bits) (last bits))))
    (define step (cons 'successor (first bits)))
    (check-not-false (packed-output-claims (list good step)))
    (call-with-refinement-solver
     (lambda ()
       (check-not-exn (lambda () (check-phase 'packed (first bits) (list good step))))
       ;; The free first bit loses the premise. The exact retry must still pass.
       (check-not-exn (lambda () (check-phase 'packed (first bits) (list conditional step))))
       (check-exn #rx"packed/physical-pins not proved"
                  (lambda () (check-phase 'packed (first bits) (list bad step))))
       (check-exn #rx"packed/successor not proved"
                  (lambda () (check-phase 'packed #t (list good step)))))))
  (test-case "large steps retain only their premise and report the failing successor part"
    (define-symbolic* flags boolean? #:length 32)
    (define premise (andmap values flags))
    (define parts (for/list ([flag flags] [i (in-naturals)])
                    (cons (successor-part (format "invariant ~a" i)) flag)))
    (define extended (append parts (list (cons (successor-part "field pending") second-ok))))
    (call-with-refinement-solver
     (lambda ()
       (check-exn exn:fail:infeasible? (lambda () (check-phase 'step #f parts)))
       (check-not-exn (lambda () (check-phase 'step premise parts)))
       ;; Leaving even one negated flag pushed would hide this last violation.
       (check-exn
        (lambda (e)
          (and (exn:fail:counterexample? e)
               (host-equal? (exn:fail:counterexample-obligation e) "step/successor")
               (regexp-match? #rx"field pending" (exn-message e))
               (host-eq? (hash-ref (exn:fail:counterexample-inputs e) "pending") #f)))
        (lambda () (check-phase 'step premise extended #:inputs (hash "pending" second-ok))))
       (check-true (sat? (solve-claim (&& (! premise) second-ok)))))))
  (test-case "incremental queries share no assertions, even after a rejected phase"
    (call-with-refinement-solver
     (lambda ()
       (define witness (solve-claim first-ok))
       (check-true (sat? (solve-claim (! first-ok))))
       (check-true (evaluate first-ok witness))
       (check-exn exn:fail:infeasible?
                  (lambda () (check-phase 'empty #f '())))
       (check-exn #rx"batch/second not proved"
                  (lambda () (check-phase 'batch first-ok goals)))
       (check-not-exn (lambda () (check-phase 'next (&& first-ok second-ok) goals)))
       (check-exn exn:fail:contract? (lambda () (solve-claim 1)))
       (check-true (sat? (solve-claim (! second-ok)))))))
  (test-case "a failed certification unwinds its private session"
    (check-exn #rx"cycle/second not proved"
               (lambda ()
                 (call-with-refinement-solver
                  (lambda () (admit-exchanges! 'cycle #t goals verdicts)))))
    (check-false (continuation-mark-set-first #f refinement-query))
    (check-not-exn
     (lambda ()
       (call-with-refinement-solver
        (lambda () (admit-exchanges! 'ordered first-ok (reverse goals) verdicts))))))
  (check-not-exn (lambda () (check-phase 'batch (&& first-ok second-ok) goals)))
  (check-exn exn:fail:infeasible?
             (lambda () (check-phase 'empty (&& first-ok (! first-ok)) (list (cons 'trivial #t)))))
  (check-exn
   (lambda (e)
     (and (exn:fail:counterexample? e)
          (host-equal? (exn:fail:counterexample-obligation e) "batch/second")
          (host-eq? (hash-ref (exn:fail:counterexample-inputs e) "second") #f)))
   (lambda ()
     (check-phase 'batch first-ok
                  (list (cons 'first first-ok) (cons 'second second-ok) (cons 'last (! first-ok)))
                  #:inputs (hash "second" second-ok))))
  (check-exn #rx"cycle/second not proved" (lambda () (admit-exchanges! 'cycle #t goals verdicts)))
  (check-not-exn (lambda () (admit-exchanges! 'ordered first-ok goals verdicts)))
  (check-not-exn (lambda () (admit-exchanges! 'ordered first-ok (reverse goals) verdicts))))

#| Compare observation names and care, and compare values exactly when cared about. |#
(define (view-agrees? actual expected #:pin-masks? [pin-masks? #f])
  (unless (host-equal? (sort (hash-keys actual) string<?) (sort (hash-keys expected) string<?))
    (error 'prove-leaf "observation schema mismatch"))
  (for/fold ([ok #t]) ([(name x) actual])
    (define y (hash-ref expected name))
    (&& ok (equal? (observation-care x) (observation-care y))
        (=> (observation-care x)
            (if pin-masks?
                (observation-matches? y (observation-value x))
                (equal? (observation-value x) (observation-value y)))))))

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

#| Mirror rsim's initial banks, including nested child states and empty sequences. |#
(define (zero-state x)
  (cond [(hash? x) (for/hash ([(k v) x]) (values k (zero-state v)))]
        [(sequence-value? x)
         (sequence-value (zero-state (sequence-value-count x))
                         (map zero-state (sequence-value-slots x)))]
        [(boolean? x) #f]
        [else (bv 0 (type-of x))]))

#| Every permitted reset must establish the start and relation from arbitrary old RTL state.
   Check the non-reset domain separately so a reset-only contract cannot pass preservation. |#
(define (check-synchronous! model spec old-domain old after project observe ports valid checks
                            #:allowed-inputs [allowed #t] #:admit-children [admit void])
  (define reset (hash-ref (edge-inputs spec) "reset"))
  (unless (boolean? reset) (error 'refinement "expected Boolean synchronous reset"))
  (define next (edge-next spec))
  (define projection (project old))
  (define related-old (projection-related? projection #t (edge-state spec)))
  (when (checking-rsim-state?)
    ;; The first tick can precede reset. In particular, resetless payloads
    ;; need no specified seed when the relation hides them behind validity.
    (define seed (zero-state (edge-state spec)))
    (check-phase 'simulation-start #t
                 (list (cons 'projection (projection-related? (project (zero-state old))
                                                              (spec-state-legal? seed) seed)))))
  (define related-next (projection-related? (project after) #t next))
  (define side (and checks (checks ports (edge-inputs spec) old after)))
  (define extra
    (if side
        (cons (cons 'checks-defined (&& (edge-defined side) (edge-legal side)))
              (for/list ([name (sort (hash-keys (edge-outputs side)) string<?)])
                (define o (hash-ref (edge-outputs side) name))
                (cons name (=> (observation-care o) (observation-value o)))))
        '()))
  (define start (for/fold ([ok #t]) ([(k type) (hash-ref model "state")])
                  (define seed (hash-ref (hash-ref model "initial") k))
                  (&& ok (or (eq? seed 'arbitrary) (at-start? (hash-ref next k) type seed)))))
  (define legal (&& old-domain (edge-legal spec) allowed))
  ;; Reset readback sees the pre-edge projection, not unrelated fresh abstract words.
  ;; Prove reset updates from the original independent states, without any old invariant.
  (define prior
    (for/hash ([(k o) (edge-outputs projection)])
      (values k (if (observation-care o) (observation-value o) (hash-ref (edge-state spec) k)))))
  (define on-reset (spec-edge-at model prior (edge-inputs spec)))
  #| Share the successor requirements, but sample the corresponding old state for each phase. |#
  (define (goals sample)
    (list* (cons 'successor related-next) (cons 'legal-next (spec-state-legal? next))
           (append (cycle-obligations sample ports observe valid old) extra)))
  (define base (&& legal reset))
  (define step (&& legal (! reset) related-old))
  ;; Child predicates are obligations on both domains. They never restrict either query.
  (admit (|| base step))
  (check-phase 'reset base
    (list* (cons 'initial start)
           (cons 'projection (&& (edge-defined projection) (edge-defined spec) (edge-legal on-reset)))
           (goals on-reset)))
  (define split (and (z3? (current-solver)) (writer-control model (edge-inputs spec))))
  (check-phase 'preservation step (goals spec) #:split split)
  (when (checking-rsim-state?)
    (check-phase 'simulation-reset (&& base related-old) (goals spec)))
  (when side
    (for ([(name o) (edge-events side)])
      (check-phase name (&& (|| base step) (observation-care o) (observation-value o)) '()))))

#| Take the snapshot of the definition being certified. The binding supplies trusted physical
   observation care and event decoding and, for synchronous leaves, an abstraction relation. |#
(define (prove-leaf definition spec-model prefixes observe #:projection [project #f] #:checks [checks #f]
                    #:check-rsim? [check-rsim? #f])
  (clean-vc!)
  (define protocol (leaf_protocol definition))
  (unless (if project (equal? protocol "single-clock-reset") (equal? protocol "combinational"))
    (error 'prove-leaf "exactly the clocked profile requires a state relation"))
  (define snapshot (formal_snapshot definition))
  (define model (spec_snapshot spec-model))
  (define masks (hash-ref model "output_masks"))
  (define spec (symbolic-spec-edge model))
  (define inputs (edge-inputs spec))
  (define allowed (allowed-inputs? model inputs))
  (define layout (leaf_layout definition (prefixes definition)))
  (define packed (pack-pins (first layout) inputs))
  (define plan (and project (prepare_transition_snapshot snapshot "clock")))
  (define old (and plan (symbolic_transition_state plan)))
  (define rtl (if plan (step_transition plan old packed) (combinational_sample snapshot packed)))
  (define ports (unpack-pins (second layout) (transition_step_outputs rtl)))
  (cond
    [plan
     (when (and check-rsim? (positive? (hash-count masks)))
       (error 'prove-leaf "masked simulation outputs require a combinational leaf"))
     (check-synchronous! model spec #t old (transition_step_state rtl) project observe ports
                         (transition_step_validity rtl) checks #:allowed-inputs allowed)]
    [else
     (unless (zero? (hash-count (edge-state spec))) (error 'prove-leaf "expected a stateless model"))
     (when checks (error 'prove-leaf "edge checks require a clocked design"))
     (define common (cycle-obligations spec ports observe (transition_step_validity rtl) old))
     ;; Substitution also preserves the concrete bits that synthesis may choose
     ;; freely. The original universal RTL obligations remain in the same query.
     (define exact
       (if (and check-rsim? (or (eq? check-rsim? 'complete) (positive? (hash-count masks))))
           (let* ([sample (combinational_sample snapshot packed #:rsim? #t)]
                  [pins (unpack-pins (second layout) (transition_step_outputs sample))])
             (for/list ([name (in-hash-keys (if (eq? check-rsim? 'complete) (edge-outputs spec) masks))])
               (define obs (hash-ref (edge-outputs spec) name))
               (define v (observation-value obs))
               (define word (if (boolean? v) (if v (bv 1 1) (bv 0 1)) v))
               (cons (format "rsim/~a" name)
                     (equal? (hash-ref pins name)
                             (if (observation-care obs) word (bv 0 (type-of word)))))))
           '()))
     (check-phase 'combinational allowed
                  (cons (cons 'domain (edge-legal spec)) (append common exact)) #:inputs inputs)])
  (refinement-result definition model protocol layout spec-model))

#| Both proof paths check care, physical pin values and transfers on the same pre-edge sample. |#
(define (cycle-obligations spec ports observe valid old)
  (define inputs (edge-inputs spec))
  (define-values (outputs events observations-defined)
    (call-with-values (lambda () (observe ports inputs old))
      (case-lambda [(outs evs) (values outs evs #t)] [(outs evs ok) (values outs evs ok)])))
  ;; Even a mistaken observer must not be able to relabel a cared physical output's value.
  (define physical (for/hash ([(key field) outputs])
                     (define bits (hash-ref ports key))
                     (define v (if (boolean? (observation-value field)) (bveq bits (bv 1 1)) bits))
                     (values key (observation (observation-care field) v))))
  (list (cons 'rtl-domain valid) (cons 'defined (&& observations-defined (edge-defined spec)))
        (cons 'outputs (view-agrees? outputs (edge-outputs spec) #:pin-masks? #t))
        (cons 'physical-pins (view-agrees? physical (edge-outputs spec) #:pin-masks? #t))
        (cons 'transfers (view-agrees? events (edge-events spec)))))

#| Prove every predicate of an occurrence before using any of its outputs. Each round
   reconnects only newly admitted models. Mutual promises cannot bootstrap one another. |#
(define (admit-cycle-inputs! graph children old inputs domain)
  (define guarded
    (for/list ([(site child) children] #:unless (hash-empty? (hash-ref child "assumptions"))) site))
  (let loop ([pending (sort guarded string<?)])
    (unless (null? pending)
      (clean-vc!)
      (define-values (_pins samples _defined) (wired-sample-at graph children old inputs pending))
      ;; Definedness is checked on the final edge. Assuming it here could hide a bad input.
      (define goals
        (for/hash ([site pending])
          (define predicates (spec-input-assumptions (hash-ref children site) (hash-ref samples site)))
          (values site (for/list ([name (sort (hash-keys predicates) string<?)])
                         (cons (format "~a/~a" site name) (hash-ref predicates name))))))
      #| The complete conjunction must hold even for arbitrary outputs of every pending site. |#
      (define (proved? site)
        (define all-hold (andmap cdr (hash-ref goals site)))
        (unsat? (solve-claim (&& domain (! all-hold)))))
      (define blocked (filter-not proved? pending))
      (cond
        [(equal? pending blocked)
         ;; Report parent inputs and the failed occurrence's pins with their actual drivers.
         (define site (car pending))
         (define witness
           (for/fold ([w inputs]) ([(pin v) (hash-ref samples site)])
             (define sink (string->immutable-string (format "~a.~a" site pin)))
             (hash-set (hash-set w sink v) (hash-ref (hash-ref graph "wires") sink) v)))
         (check-phase 'cycle-input domain (hash-ref goals site) #:inputs witness)
         (error 'cycle-input "could not establish all child predicates at ~a" site)]
        [else (loop blocked)]))))

#| Cut at certified direct occurrences. Parent-local logic is lowered from the actual
   RTL and shares the dependency schedule, but never receives a child certificate. |#
(define (prove-composition definition spec-model prefixes bool evidence build)
  (clean-vc!)
  (define layout (leaf_layout definition (prefixes definition)))
  (define models (make-hash))
  #| Keep the typed IR for scheduling and check it against the snapshot actually proved. |#
  (define (resolve site child)
    (define proof (hash-ref evidence site (lambda () (error 'cycle-view "missing cycle evidence for ~a" site))))
    (define snapshot (certified-cycle-model proof child (leaf_layout child (prefixes child)) #t (leaf_protocol child)))
    (define source (refinement-result-source proof))
    (unless (host-equal? (spec_snapshot source) snapshot) (error 'cycle-view "changed child cycle model"))
    (hash-set! models site source)
    source)
  (define graph (composition_snapshot (bind_occurrences definition resolve bool prefixes)))
  (unless (= (hash-count models) (hash-count evidence)) (error 'cycle-view "unexpected child cycle evidence"))
  (define children (hash-ref graph "children"))
  (for ([(site proof) evidence]
        #:when (host-equal? (refinement-result-protocol proof) "single-clock-reset"))
    (define pin (string->immutable-string (string-append site ".reset")))
    (unless (host-equal? (hash-ref (hash-ref graph "wires") pin #f) "reset")
      (error 'cycle-view "expected direct parent reset at ~a" site)))
  (define-values (observe project checks) (build (make-immutable-hash (hash->list models))))
  (define model (spec_snapshot spec-model))
  (define spec (symbolic-spec-edge model))
  (define inputs (edge-inputs spec))
  ;; Reset starts from arbitrary local registers as well as independent child states.
  ;; In particular the local actor's concrete replay seeds impose no proof assumptions.
  (define old (for/hash ([(site child) children]) (values site (symbolic-spec-state child))))
  (define-values (pins steps settled) (wired-edge-at graph children old inputs))
  (define next (for/hash ([(site e) steps]) (values site (edge-next e))))
  (define valid (for/fold ([ok settled]) ([e (hash-values steps)])
                  (&& ok (edge-legal e) (edge-defined e) (spec-state-legal? (edge-next e)))))
  (define ports (unpack-pins (second layout) (pack-pins (second layout) pins)))
  (check-synchronous! model spec (andmap spec-state-legal? (hash-values old))
                      old next project observe ports valid checks
                      #:allowed-inputs (allowed-inputs? model inputs)
                      #:admit-children (lambda (domain) (admit-cycle-inputs! graph children old inputs domain)))
  (refinement-result definition model "single-clock-reset" layout spec-model))

#| Induct directly over a clocked implementation and an independent exchange monitor.
   Admission reads the actual output pins, never outputs predicted by the consumer spec.
   All enabled assertions and partial-operation domains remain conclusions. |#
(define (check-rtl-exchange! definition layout signature monitor sample relation checks environment sites signature-of
                             #:discharge [requirements (hash)] #:timing [timing #f])
  (match-define (list root input-types output-types) signature)
  (define defs (for/hash ([(k s) sites]) (values k (monitor-site-definition s))))
  ;; Only a private register path can opt a stateful subtree into the local
  ;; transition. It cannot also be an opaque occurrence in this proof.
  (define local-sites
    (for*/hash ([model (list relation checks)] [key (hash-keys (hash-ref model "inputs"))]
                [match (in-value (regexp-match #rx"^local[.]([^.]+)[.]" key))] #:when match)
      (define site (second match))
      (when (hash-has-key? defs site) (error 'exchange "cannot inspect sealed occurrence: ~a" site))
      (values site #t)))
  (define plan (prepare_transition_snapshot (if (zero? (hash-count defs)) (formal_snapshot definition)
                                                (cut_snapshot definition defs local-sites)) "clock" #:watch-sync? #t))
  (define old (symbolic_transition_state plan))
  (define inputs (fresh-fields input-types))
  (define opened (for/hash ([(k d) defs]) (values k (fresh-fields (third (signature-of d))))))
  (define packed (for*/fold ([h (pack-pins (first layout) inputs)]) ([(k s) sites]
                   [(pin v) (pack-pins (second (monitor-site-layout s)) (hash-ref opened k))])
                   (hash-set h (format "@~a.~a" k pin) v)))
  (define rtl (step_transition plan old packed #:watch watched-address))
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
  ;; The cut transition exposes the actual child drivers, including any local
  ;; logic. Check current-input premises before releasing conditional verdicts,
  ;; independently of the parent's history, assertions and exchange assumptions.
  (when (ormap guarded-site? (hash-values sites))
    (define pins-by-site
      (for/hash ([k (hash-keys sites)]) (values k (list (hash-ref connected k) (hash-ref opened k)))))
    (admit-monitor-inputs! sites pins-by-site inputs public-outputs #t check-phase #:pending requirements))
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
    ;; Report the same failing occurrence even when several siblings violate their premises.
    (define goals
      (for/list ([site (sort (hash-keys required-edges) string<?)])
        (cons site (monitor-allowed? (car (hash-ref required-edges site))))))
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
    #:reset-projection (hint-edge relation later after #:required req-next #:abstract (spec-initial-state monitor)))
  ;; Assertions have just been discharged on the admitted protocol. Check pin
  ;; timing separately, without importing any monitor invariant or verdict.
  (and timing
       (prove-exchange-cycle definition layout root timing sites inputs pins old rtl opened connected)))

#| Reuse the cut transition for parents with temporal contracts. Each child's
   actual output is one open net shared by all consumers. Constrain only cared
   samples by its independently proved, unconditional timing equations. This
   also handles registered feedback without ordering actors by instance name. |#
(define (prove-exchange-cycle definition layout root timing sites inputs pins old rtl opened connected)
  (match-define (list source build evidence) timing)
  (define model (spec_snapshot source))
  (unless (hash-empty? (hash-ref model "assumptions"))
    (error 'exchange "temporal contracts require unconditional cycle predictions"))
  (define children
    (for/hash ([(site binding) sites])
      (define proof (hash-ref evidence site))
      (define child (certified-cycle-model proof (monitor-site-definition binding) (monitor-site-layout binding)))
      (define src (refinement-result-source proof))
      (unless (host-equal? child (spec_snapshot src)) (error 'exchange "changed child cycle model"))
      (values site src)))
  (define-values (observe project checks) (build children))
  (define spec (spec-edge-at model (symbolic-spec-state model) inputs))
  (define steps
    (for/hash ([(site child) children])
      (define m (spec_snapshot child))
      (define step (spec-edge-at m (symbolic-spec-state m) (hash-ref connected site)))
      (for ([pin (hash-keys (hash-ref opened site))])
        (unless (hash-has-key? (edge-outputs step) pin)
          (error 'exchange "unmodeled child output: ~a.~a" site pin)))
      (values site step)))
  #| Qualify local registers separately from the public state of each occurrence. |#
  (define (state registers select)
    (define prefix (string-append root "."))
    (define local (for/hash ([(key value) registers] #:when (string-prefix? key prefix))
                    (values (substring key (string-length prefix)) value)))
    (hash-set (for/hash ([(site e) steps]) (values site (select e))) "@local" local))
  (define wired
    (for/fold ([ok #t]) ([(site e) steps])
      (for/fold ([ok (&& ok (edge-legal e))]) ([(pin v) (edge-outputs e)])
        (&& ok (=> (observation-care v)
                   (observation-matches? v (hash-ref (hash-ref opened site) pin)))))))
  ;; Partial RTL operations must be defined even outside the protocol domain.
  (define valid
    (for/fold ([ok (for/and ([e (hash-values steps)])
                     (&& (edge-defined e) (spec-state-legal? (edge-next e))))])
              ([ob (transition_step_obligations rtl)] #:when (or (checking-rsim-state?) (host-equal? (hash-ref ob "kind") "domain")))
      (&& ok (hash-ref ob "condition"))))
  (check-synchronous! model spec wired
    (state old edge-state) (state (transition_step_state rtl) edge-next)
    project observe pins valid checks)
  (refinement-result definition model "single-clock-reset" layout source))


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
(define (check-cycle-monitor! cycle definition layout monitor-model relation ins outs sample #:retain-premises? [retain? #f]
                              #:sample-depth [depth 1])
  (unless (exact-positive-integer? depth) (error 'cycle-view "invalid sample depth"))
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
     #| Advance both machines with fresh inputs and fresh values for uncared pins.
        Never use a later verdict to restrict an earlier obligation. |#
     (define (advance state history)
       (define later (spec-edge-at model state (fresh-fields (hash-ref model "inputs"))))
       (define-values (b ok p) (read-edge later))
       (define step (spec-edge-at monitor history b))
       (define-values (aggregate named)
         (partition (lambda (v) (equal? (car v) "allowed")) (verdicts step)))
       (values later step
               (append (list (cons 'defined (&& ok p (edge-legal later) (edge-defined later)
                                                (spec-state-legal? (edge-next later)) (edge-defined step))))
                       named aggregate (list (cons 'accepted (monitor-allowed? step))))))
     ;; A reset is a proved predecessor. Cover every shorter prefix before
     ;; using a window of depth accepted edges as the induction hypothesis.
     (define covers (hash-ref monitor "events"))
     (define hits
       (for/fold ([hits (hash)] [prior e] [history initial] [prefix (&& legal (hash-ref inputs "reset"))]
                  #:result hits)
                 ([i (in-range 1 (if (hash-empty? covers) depth (+ depth 2)))])
         (define-values (later step goals) (advance (edge-next prior) history))
         (when (< i depth) (check-phase (format "adjacent-base-~a" i) prefix goals))
         (define valid (&& prefix (andmap cdr goals)))
         (values (for/fold ([found hits]) ([(k obs) (edge-events step)])
                   (hash-set found k (|| (hash-ref found k #f)
                                         (&& valid (! (hash-ref (edge-inputs later) "reset"))
                                             (observation-care obs) (observation-value obs)))))
                 later (edge-next step) valid)))
     (for/fold ([previous e] [prior first] [prefix (&& legal (monitor-allowed? first))] #:result (void))
               ([i (in-range 1 (add1 depth))])
       (define-values (later step goals) (advance (edge-next previous) (edge-next prior)))
       (when (= i depth)
         (check-phase (if (= depth 1) 'adjacent-pair (format "adjacent-window-~a" depth)) prefix goals))
       (values later step (&& prefix (andmap cdr goals))))
     (for ([(name hit) hits]) (check-phase (format "cover/~a" name) hit '()))]
    [(host-equal? protocol "combinational")
     (unless (and (zero? (hash-count (hash-ref monitor "state"))) (zero? (hash-count (hash-ref projection "events"))))
       (error 'cycle-view "a clockless monitor must be stateless with no projection invariants"))
     (define step (spec-edge-at monitor (hash) batch))
     (check-phase 'cycle-view-combinational domain
       (append obligations (monitor-goals step)))
     (check-monitor-covers! check-phase domain step)]
    [else
     (check-monitor-edge! (lambda (phase premise goals) (check-phase (format "cycle-view-~a" phase) premise goals))
                          monitor batch (hash-ref inputs "reset") domain
                          (project (edge-state e)) (project (edge-next e)) (project (spec-initial-state model #:arbitrary? #t))
                          obligations)])
  (hash-ref model "assumptions"))

#| Sample both sides of an exact one-child RTL boundary. Child outputs are arbitrary;
   execute and prove defined only the parent wiring and registers. Issues no evidence. |#
(define (symbolic-wrapper-cut top layout bool site expected child-layout visible)
  (define-values (inputs outputs edges pins _unrestricted)
    (open-monitor-sites top layout bool (hash site (monitor-site expected child-layout visible #f)) check-phase))
  (match-define (list ci co) (hash-ref pins site))
  (values inputs outputs edges ci co))
