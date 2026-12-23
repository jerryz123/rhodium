#lang rosette
#| Replays uncut combinational or clocked RTL against concrete cycle and transaction models. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match "replay.rhm"
         (only-in "rtl-boundary.rhm" clocked_pin_schema interface_prefixes transaction_parts)
         "../rhodium/formal/engine.rkt"
         (only-in "../rhodium/formal/port-types.rhm" leaf_layout)
         (only-in "../rhodium/formal/refinement.rkt" pack-pins unpack-pins check-refinement-phase!)
         (only-in "../rhodium/formal/snapshot.rhm" formal_snapshot)
         (only-in "../rhodium/formal/spec.rhm" spec_snapshot assumption_failure_name)
         (only-in "../rhodium/formal/spec-engine.rkt" spec-edge-at edge-events edge-defined
                  observation-care observation-value observation sequence-value symbolic-spec-edge
                  edge-next edge-inputs edge-legal edge-state edge-outputs)
         (only-in "../rhodium/formal/wiring.rhm" leaf_protocol))
(provide check-replay check-replay-case transaction-plan)

#| Isolate the monitor when a bad wire also fails timing. |#
(define (transaction-plan plan)
  (match plan
    [(list "cycle-parent" _ (not #f) _ parent) parent]
    [(list "cycle-leaf" _ _ _ _ parent) parent]
    [_ (error 'check "expected independent cycle and transaction proofs")]))

#| Replay input-only and bidirectional requirements on the same physical sample. |#
(define (pin-requirement declaration top)
  (define plan (transaction-plan (declaration top #:proof_plan #t)))
  (match plan
    [(list* "parent" _ _ (list "exchange" requirement) _) requirement]
    [(list* "parent" _ _ (and requirement (not #f)) _) requirement]
    [(list "forward" _ _ _ (and requirement (not #f))) requirement]
    [_ (error 'replay "expected a temporal requirement")]))

#| Enumerate small stateless boundaries without multiplying a wide payload space. |#
(define (exhaustive-inputs top)
  (unless (equal? (leaf_protocol top) "combinational")
    (error 'replay "exhaustive inputs require a combinational design"))
  (match-define (list _ ins _) (clocked_pin_schema top))
  (define keys (sort (hash-keys ins) string<?))
  (define width (for/sum ([sort (hash-values ins)]) (match sort [(list "bits" w) w] [_ 1])))
  (when (> width 12) (error 'replay "use explicit rows above 12 input bits"))
  (for/list ([n (in-range (arithmetic-shift 1 width))])
    (for/fold ([pins (hash)] [lo 0] #:result pins) ([k keys])
      (match (hash-ref ins k)
        [(list "bits" w) (values (hash-set pins k (bitwise-bit-field n lo (+ lo w))) (+ lo w))]
        [(list "bool") (values (hash-set pins k (bitwise-bit-set? n lo)) (add1 lo))]))))

#| The physical boundary owns the logical pin types. Reject missing, extra and
   truncated inputs before supplying the identical sample to both models. |#
(define (check-inputs ins row)
  (unless (= (hash-count row) (hash-count ins)) (error 'replay "expected one value per input"))
  (for ([(k sort) ins])
    (define v (hash-ref row k))
    (unless (match sort
              [(list "bool") (boolean? v)]
              [(list "bits" w) (and (exact-nonnegative-integer? v) (<= (integer-length v) w))])
      (error 'replay "invalid value for ~a: ~a" k v))))

#| A public monitor can sample a different vocabulary than the cycle model.
   For a combinational leaf, use its explicit physical event mapping if present. |#
(define (event-reader top declaration model view)
  (define physical
    (and (equal? (leaf_protocol top) "combinational")
         (match (declaration top #:proof_plan #t)
           [(list "leaf" _ _ _ _ (list* _ pins _)) (and (positive? (hash-count (hash-ref pins "events"))) pins)]
           [_ #f])))
  (if physical
      (lambda (pins)
        (define edge
          (spec-edge-at physical (hash)
            (for/hash ([(key sort) (hash-ref physical "inputs")])
              (define v (hash-ref pins key))
              (values key (if (boolean? v) v (bv v (second sort)))))))
        (unless (edge-defined edge) (error 'replay "undefined physical event mapping"))
        (for/hash ([(k obs) (edge-events edge)] #:when (observation-care obs))
          (define v (observation-value obs))
          (values k (if (boolean? v) v (bitvector->natural v)))))
      ;; An input-driven cycle can publish a subset of the transaction sampler.
      ;; Compare exactly that schema, including an absent event on an idle edge.
      (let ([names (hash-ref (spec_snapshot model) "events")]
            [select (and view (pin-selector view))])
        (when (and (not view) (not (hash-empty? names)))
          (error 'replay "cycle events require a physical event reader"))
        (lambda (pins)
          (for/hash ([(name value) (if view (sample_events view (select pins)) (hash))]
                     #:when (hash-has-key? names name))
            (values name value))))))

#| Preserve assertion failures alongside each pre-edge sample. A concrete replay
   seeds registers with zero. A symbolic proof quantifies over every legal seed. |#
(define (rtl-stepper top #:cycle [model #f] #:observe [observe #f] #:initial [initial #f]
                     #:probe [probe #f] #:possible [possible (hash)])
  (define snapshot (formal_snapshot top))
  (define plan (and (equal? (leaf_protocol top) "single-clock-reset")
                    (prepare_transition_snapshot snapshot "clock")))
  (match-define (list _ ins outs) (clocked_pin_schema top))
  (match-define (list il ol) (leaf_layout top (interface_prefixes top)))
  (when (and initial (not plan)) (error 'replay "register probes require clocked RTL"))
  (define registers (or initial (and plan (for/hash ([r (transition_registers plan)]) (values (hash-ref r "name") 0)))))
  (define predict (and model (cycle_stepper model)))
  (define i 0)
  (lambda (row)
    (check-inputs ins row)
    (define packed (pack-pins il row))
    (define edge (if plan (step_transition plan registers packed)
                     (combinational_sample snapshot packed #:rsim? #t)))
    (when plan (set! registers (transition_step_state edge)))
    (define outputs (unpack-pins ol (transition_step_outputs edge)))
    (define pins
      (for/fold ([all row]) ([(k v) outputs])
        ;; Choose concrete padding for unspecified RAM reads.
        (define x (if (concrete? v) v (evaluate v (complete-solution (sat) (symbolics v)))))
        (hash-set all k (if (equal? (hash-ref outs k) '("bool")) (bveq x (bv 1 1)) (bitvector->natural x)))))
    (when probe
      ;; Each requested value needs a separate witness. Keep unspecified bits
      ;; out of the concrete probe instead of arbitrarily choosing their value.
      (for ([(k words) possible])
        (define v (hash-ref registers k))
        (unless (pair? words) (error 'replay "empty candidate list for ~a" k))
        (for ([word words])
          (unless (and (exact-nonnegative-integer? word) (<= (integer-length word) (bitvector-size (type-of v)))
                       (sat? (solve (assert (bveq v (bv word (type-of v)))))))
            (error 'replay "edge ~a cannot establish ~a = ~a" i k word))))
      (define next
        (for/hash ([(k v) registers] #:unless (hash-has-key? possible k))
          (unless (concrete? v) (error 'replay "undetermined register: ~a" k))
          (values k (bitvector->natural v))))
      (define sites
        (for/hash ([o (transition_step_obligations edge)] #:when (equal? (hash-ref o "kind") "assertion"))
          (values (hash-ref o "label") (hash-ref (hash-ref o "diagnostic") "module_path"))))
      (unless (eq? #t (probe i pins next sites)) (error 'replay "register oracle failed at edge ~a" i)))
    (when predict
      (define-values (expected batch) (predict row))
      (for ([(pin value) expected])
        (define actual (hash-ref pins pin))
        (unless (equal? actual value)
          (error 'replay "edge ~a ~a: RTL ~a, cycle ~a" i pin actual value)))
      (when observe
        (define actual (observe pins))
        (unless (equal? (for/hash ([(k v) actual]) (values k v)) (for/hash ([(k v) batch]) (values k v)))
          (error 'replay "edge ~a events: RTL ~a, cycle ~a" i actual batch))))
    (set! i (add1 i))
    (list pins (for/list ([o (transition_step_obligations edge)] #:unless (hash-ref o "condition"))
                 (or (hash-ref o "label" "domain") "@unlabeled")))))

#| Reject failed RTL obligations before interpreting the sample as a transfer. |#
(define (checked-stepper top)
  (define tick (rtl-stepper top))
  (lambda (inputs)
    (match-define (list pins faults) (tick inputs))
    (unless (null? faults) (error 'rtl-replay "failed obligations: ~a" faults))
    pins))

#| A sampler reads only its declared physical subset, even on a wider wrapper. |#
(define (pin-selector view)
  (define-values (sampler _monitor _ins _outs) (transaction_parts view))
  (define keys (hash-keys (hash-ref (spec_snapshot sampler) "inputs")))
  (lambda (raw) (for/hash ([k keys]) (values k (hash-ref raw k)))))

#| Keep a separate accepted history for each guarantee and environmental requirement. |#
(define (monitor-reader view)
  (define history #f)
  (define select (pin-selector view))
  (lambda (raw)
    (define pins (select raw))
    (define-values (next verdict) (replay_sample view history pins))
    (set! history next)
    (define failed (sort (for/list ([(k ok) verdict] #:unless (or ok (equal? k "allowed"))) k) string<?))
    (unless (equal? (hash-ref verdict "allowed") (null? failed))
      (error 'replay "inconsistent verdict: ~a" verdict))
    (values pins failed)))

#| Check sampled values as ordinary maps regardless of the caller's hash equality mode. |#
(define (check-sample i what actual expected)
  (unless (equal? actual expected)
    (error 'replay "edge ~a ~a: expected ~a, got ~a" i what expected actual)))

#| Require a real observation even when no cycle predictor applies to faulty wiring. |#
(define (check-rows top rows)
  (unless (pair? rows) (error 'replay "empty trace"))
  (when (and (equal? (leaf_protocol top) "single-clock-reset")
             (not (eq? (hash-ref (caar rows) "reset" #f) #t)))
    (error 'replay "start clocked replay with reset")))

#| Check a directed trace against independent pin, batch and diagnostic expectations.
   Only the good implementation is required to agree with its cycle predictor. |#
(define (run-replay top spec mutant requirement oracle prefix rows)
  (define dut (or mutant top))
  (check-rows dut rows)
  (when (and (positive? prefix) (or (not mutant) (> prefix (length rows))))
    (error 'replay "a matching prefix needs a mutant and enough rows"))
  (when (and mutant (not oracle)
             (for/and ([row rows])
               (match-define (list _ expected _ failures req faults) row)
               (and (hash-empty? expected) (null? failures) (null? req) (null? faults))))
    (error 'replay "expected a failing edge or explicit output on faulty RTL"))
  (define reference (and (positive? prefix) (checked-stepper top)))
  ;; A pin-only declaration has no transaction sampler or monitor history.
  (define-values (_ allowed) (procedure-keywords spec))
  (define view (and (or (not allowed) (memq '#:transaction_view allowed))
                    (spec top #:transaction_view #t)))
  (define required
    (match requirement
      [#t (pin-requirement spec top)]
      [(list child-spec child) (pin-requirement child-spec child)]
      [_ requirement]))
  (define model (and (not mutant) (spec top)))
  (prepare_replay model view required)
  (define read-guarantees (and view (monitor-reader view)))
  (define read-requirements (and required (monitor-reader required)))
  (define tick (rtl-stepper dut #:cycle model #:observe (and model (event-reader top spec model view))))
  (match-define (list _ _ outputs) (clocked_pin_schema dut))
  (define pins
    (for/list ([row rows] [i (in-naturals)])
      (match-define (list inputs expected events failures requirements assertions) row)
      (match-define (list raw faults) (tick inputs))
      (when (< i prefix) (check-sample i 'reference raw (reference inputs)))
      (check-sample i 'assertions (sort faults string<?) assertions)
      (for ([(k v) expected])
        (unless (hash-has-key? outputs k) (error 'replay "unknown output ~a" k))
        (check-sample i k (hash-ref raw k) v))
      (when (or read-guarantees events (pair? failures))
        (unless read-guarantees (error 'replay "missing transaction monitor"))
        (define-values (sample failed) (read-guarantees raw))
        (check-sample i 'guarantees failed failures)
        (when events
          (check-sample i 'events (for/hash ([(k v) (sample_events view sample)]) (values k v))
                        (for/hash ([(k v) events]) (values k v)))))
      (when (or read-requirements (pair? requirements))
        (unless read-requirements (error 'replay "missing requirement monitor"))
        (define-values (_ errors) (read-requirements raw))
        (check-sample i 'requirements errors requirements))
      raw))
  (when oracle
    (unless (eq? #t (oracle pins)) (error 'replay "physical pin oracle failed"))))

#| Leave startup registers symbolic. Check assertions and every requested output for
   all seeds, without assuming agreement on earlier cycles or choosing RAM padding. |#
(define (check-rtl-trace top rows)
  (unless (equal? (vc) vc-true) (error 'replay "unexpected ambient verification condition"))
  (check-rows top rows)
  (match-define (list _ ins outs) (clocked_pin_schema top))
  (match-define (list il ol) (leaf_layout top (interface_prefixes top)))
  (define plan (prepare_transition_snapshot (formal_snapshot top) "clock"))
  (unless (for/or ([row rows]) (positive? (hash-count (second row))))
    (error 'replay "expected at least one output assertion"))
  (for/fold ([state (symbolic_transition_state plan)]) ([row rows] [i (in-naturals)])
    (match-define (list inputs expected #f '() '() '()) row)
    (check-inputs ins inputs)
    (define edge (step_transition plan state (pack-pins il inputs)))
    (define ports (unpack-pins ol (transition_step_outputs edge)))
    (define valid
      (for/fold ([ok (transition_step_validity edge)]) ([(k v) expected])
        (define sort (hash-ref outs k))
        (check-inputs (hash k sort) (hash k v))
        (define want (match sort [(list "bool") (bv (if v 1 0) 1)] [(list "bits" w) (bv v w)]))
        (&& ok (bveq (hash-ref ports k) want))))
    (define answer (solve (assert (! valid))))
    (unless (unsat? answer) (error 'replay "edge ~a not proved: ~a" i answer))
    (transition_step_state edge)))

#| Check every cared output and require a named input assumption error
   on the precise edge where the symbolic witness violates its premise. |#
(define (check-model-trace model rows predicate)
  (unless (pair? rows) (error 'replay "empty model trace"))
  (prepare_replay model)
  (define step (cycle_stepper model))
  (for ([row rows] [i (in-naturals)])
    (match-define (list inputs expected #f '() '() '()) row)
    (cond
      [(and predicate (= (add1 i) (length rows)))
       (unless (hash-empty? expected) (error 'replay "no outputs on a rejected edge"))
       (define e (with-handlers ([exn:fail? values]) (step inputs) #f))
       (unless e (error 'replay "expected violation of ~a" predicate))
       (unless (equal? (assumption_failure_name e) predicate) (raise e))]
      [else
       (define-values (outputs _) (step inputs))
       (check-sample i 'outputs (for/hash ([(k v) outputs]) (values k v))
                     (for/hash ([(k v) expected]) (values k v)))])))

#| Compare expected and symbolic edges. Complete model tables must be exhaustive;
   hand-authored refinement samples deliberately select physical register images.
   Ignore unused slots but quantify over every possible value of their padding. |#
(define (check-table snapshot table #:exhaustive? [exhaustive? #t])
  (unless (and (pair? table) (hash-empty? (hash-ref snapshot "assumptions")))
    (error 'replay "expected a nonempty table for an unconditional model"))
  (define e (symbolic-spec-edge snapshot))
  #| Bind every symbolic scalar in the logical value to the matching concrete value.
     A concrete assignment must exhibit each row, including its occupancy. |#
  (define (matches x v [bindings #f])
    (match x
      [(sequence-value n cells)
       (unless (and (list? v) (<= (length v) (length cells))) (error 'replay "invalid sequence in table"))
       (&& (matches n (length v) bindings)
           (for/fold ([ok #t]) ([cell cells] [word v]) (&& ok (matches cell word bindings))))]
      [_
       (define want
         (cond [(and (boolean? x) (boolean? v)) v]
               [(and (bv? x) (exact-nonnegative-integer? v) (<= (integer-length v) (bitvector-size (type-of x))))
                (bv v (type-of x))]
               [else (error 'replay "invalid value for table field: ~a" v)]))
       (when bindings (hash-set! bindings x want))
       (equal? x want)]))
  #| Sparse observations must agree on both care and every cared payload. |#
  (define (same fields expected [bindings #f])
    (unless (for/and ([k (hash-keys expected)]) (hash-has-key? fields k))
      (error 'replay "unknown table field"))
    (for/fold ([ok #t]) ([(k x) fields])
      (&& ok (match x
               [(observation present data)
                (if (hash-has-key? expected k) (&& present (matches data (hash-ref expected k))) (! present))]
               [_ (matches x (hash-ref expected k) bindings)]))))
  (define-values (covered mismatch)
    (for/fold ([covered #f] [mismatch #f]) ([entry table] [i (in-naturals)])
      (match-define (list state inputs outputs events after) entry)
      (define bindings (make-hash))
      (define row (&& (same (edge-state e) state bindings) (same (edge-inputs e) inputs bindings)))
      (unless (eq? #t (evaluate (&& row (edge-legal e)) (sat (make-immutable-hash (hash->list bindings)))))
        (error 'replay "no legal symbolic assignment for row ~a" i))
      (define agrees (&& (same (edge-outputs e) outputs) (same (edge-events e) events) (same (edge-next e) after)))
      (values (|| covered row) (|| mismatch (&& row (! agrees))))))
  (check-refinement-phase! 'model-table #t
    (append (if exhaustive? (list (cons 'coverage (equal? covered (edge-legal e)))) '())
            (list (cons 'defined (=> covered (edge-defined e)))
                  (cons 'agreement (! mismatch))))))

#| Each named scenario owns its input prefix and starts with fresh state. |#
(define (check-replay-case scenario)
  (match scenario
    [(list "concrete" _ top spec mutant requirement oracle prefix rows)
     (run-replay top spec mutant requirement oracle prefix rows)]
    [(list "table" _ snapshot rows) (check-table snapshot rows)]
    [(list "relation" _ snapshot rows) (check-table snapshot rows #:exhaustive? #f)]
    [(list "registers" _ top initial rows probe possible)
     (unless (pair? rows) (error 'replay "empty physical trace"))
     (define tick (rtl-stepper top #:initial initial #:probe probe #:possible possible))
     (for ([row rows] [i (in-naturals)])
       (match-define (list inputs (app hash-count 0) #f '() '() assertions) row)
       (match-define (list _ faults) (tick inputs))
       (check-sample i 'assertions (sort faults string<?) assertions))]
    [(list "model" _ model rows predicate) (check-model-trace model rows predicate)]
    [(list "symbolic" _ top rows) (check-rtl-trace top rows)]))

#| Normalize JSON columns into the same edge format as programmatically generated traces. |#
(define (check-replay top spec reference replay)
  (define exhaustive? (equal? replay "exhaustive"))
  (define mutant (and (not (eq? reference top)) top))
  (define data (if exhaustive? (hasheq) replay))
  (define rows
    (cond
      [exhaustive? (exhaustive-inputs top)]
      [else
       (define keys (hash-ref data 'pins))
       (unless (and (andmap string? keys) (not (check-duplicates keys))
                    (andmap (lambda (k) (memq k '(pins rows events failures outputs requirements assertions))) (hash-keys data)))
         (error 'replay "invalid pin list or replay field"))
       (for/list ([row (hash-ref data 'rows)])
         (unless (= (length row) (length keys)) (error 'replay "expected one column per pin"))
         (for/hash ([k keys] [v row]) (values k v)))]))
  #| Validate column lengths before iteration so a short expectation cannot truncate the trace. |#
  (define (column name default)
    (define xs (hash-ref data name (make-list (length rows) default)))
    (unless (and (list? xs) (= (length xs) (length rows))) (error 'replay "expected one entry in ~a per edge" name))
    xs)
  #| JSON keys are symbols, whereas sample names in an executable specification are strings. |#
  (define (fields h) (for/hash ([(k v) h]) (values (string->immutable-string (symbol->string k)) v)))
  (define failures (column 'failures '()))
  (define assertions (column 'assertions '()))
  (define requirements (column 'requirements '()))
  (define outputs (column 'outputs (hash)))
  (run-replay reference spec mutant (hash-has-key? data 'requirements) #f 0
    (for/list ([inputs rows] [expected outputs] [events (column 'events #f)]
               [bad failures] [req requirements] [faults assertions])
      (list inputs (fields expected) (and events (fields events)) bad req faults))))
