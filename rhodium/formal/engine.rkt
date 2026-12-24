#lang rosette
#| Interprets packed RTL for combinational equivalence and explicit single-clock register steps. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/list racket/promise
         racket/match
         racket/set
         (rename-in "preflight.rhm" [indexed_row indexed-row]
                    [port_map port-map] [validate_assumptions validate-assumptions])
         (prefix-in plan: "transition-plan.rhm"))

(provide exn:fail:formal:unsupported?
         check_equivalent_snapshots
         interpret_snapshot
         combinational_sample
         prepare_transition_snapshot
         transition_registers
         symbolic_transition_state
         symbolic_transition_inputs
         step_transition
         transition_step_outputs
         transition_step_state
         transition_step_obligations
         transition_step_validity
         preflight_snapshot
         engine_result_status
         engine_result_message
         engine_result_inputs
         engine_result_choices
         engine_result_differences
         engine_result_diagnostic
         formal_engine_result)

(struct formal-engine-result (status message inputs differences diagnostic choices) #:transparent)
(struct exn:fail:formal:unsupported exn:fail (diagnostic) #:transparent)
(struct validity-obligation (condition module operation path) #:transparent)
(struct transition-step (outputs state obligations) #:transparent)
;; Exposes precise predicates so the typed Rhombus facade does not treat
;; opaque engine results as unrestricted foreign values.
(define formal_engine_result formal-engine-result?)

#| Return the outcome tag used by the Rhombus facade. |#
(define (engine_result_status result)
  (formal-engine-result-status result))

#| Expose the optional explanation for a non-success result. |#
(define (engine_result_message result)
  (formal-engine-result-message result))

#| Return the complete input assignments for concrete replay. |#
(define (engine_result_inputs result)
  (formal-engine-result-inputs result))

#| Keep synthesis witnesses separate from user-driven input ports. |#
(define (engine_result_choices result)
  (formal-engine-result-choices result))

#| Return paired output values that disagree on replay. |#
(define (engine_result_differences result)
  (formal-engine-result-differences result))

#| Expose the failing IR location when available. |#
(define (engine_result_diagnostic result)
  (formal-engine-result-diagnostic result))

#| Preserve the public unsupported result while concrete validation stays solver-free. |#
(define (reject-diagnostic d)
  (raise (exn:fail:formal:unsupported (hash-ref d "message") (current-continuation-marks) d)))

#| Validate the whole snapshot and index its definitions before symbolic execution. |#
(define (validate-and-index snapshot) (validate_and_index snapshot reject-diagnostic))

#| Report unsupported semantics before starting a solver query. |#
(define (preflight_snapshot snapshot)
  (define d (snapshot_diagnostic snapshot))
  (and d (formal-engine-result "unsupported" (hash-ref d "message") '() '() d '())))

#| Read the type's canonical bitvector width. |#
(define (type-width type)
  (required type "width" "type"))

#| Get the packed width from a value descriptor. |#
(define (value-width value)
  (type-width (required value "type" "value")))

#| Resolve a value ID in this module's value table. |#
(define (module-value module id)
  (indexed-row (hash-ref module "value_index") id "value"))

#| Resolve a place ID in this module's place table. |#
(define (module-place module id)
  (indexed-row (hash-ref module "place_index") id "place"))

#| Read an opcode-specific attribute from its snapshot record. |#
(define (operation-attribute operation name)
  (required (required operation "attributes" "operation") name "operation attributes"))

#| Encode a logical result as a one-bit hardware value. |#
(define (bv-boolean condition)
  (if condition (bv 1 1) (bv 0 1)))

#| Concatenate packed fields in their supplied significance order. |#
(define (pack-concat values)
  (if (= (length values) 1)
      (car values)
      (apply concat values)))

#| Interpret unequal operand widths and oversized shift amounts at the hardware width. |#
(define (normalize-shift opcode value amount value-width amount-width)
  (define shift
    (match opcode
      ["rtl.shl" bvshl]
      ["rtl.shru" bvlshr]
      ["rtl.shrs" bvashr]))
  (cond
    [(= value-width amount-width) (shift value amount)]
    [(< amount-width value-width)
     (shift value (zero-extend amount (bitvector value-width)))]
    [else
     (define widened
       (if (equal? opcode "rtl.shrs")
           (sign-extend value (bitvector amount-width))
           (zero-extend value (bitvector amount-width))))
     (extract (sub1 value-width) 0 (shift widened amount))]))

#| Find the packed high and low bit positions for a named record field. |#
(define (record-field-range type field-name)
  (define total (type-width type))
  (let loop ([fields (required type "fields" "record type")]
             [consumed 0])
    (unless (pair? fields)
      (error 'rhodium-formal "record snapshot has no field named ~a" field-name))
    (define field (car fields))
    (define width (type-width (required field "type" "record field")))
    (if (equal? (required field "name" "record field") field-name)
        (values (- total consumed 1) (- total consumed width))
        (loop (cdr fields) (+ consumed width)))))

#| Construct the selector validity predicate without enumerating choices. |#
(define (exactly-one-bv value width)
  (define zero (bv 0 width))
  (&& (! (bveq value zero))
      (bveq (bvand value (bvsub value (bv 1 width))) zero)))

;; A child can return data before the consumer has supplied its ready pin.
;; Bind its drivers first, then follow individual outputs through those bindings.
(struct occurrence (outputs check-domains))

#| Each operation result has one arbitrary completion per occurrence and sample.
   The value memo shares it across fanout. Independent designs never share it. |#
(define (fresh-completion path id width)
  (constant (gensym 'free) (bitvector width)))

#| The two-state rsim backend fills every unspecified bit with zero. |#
(define (zero-completion path id width) (bv 0 width))

#| Bind one occurrence without evaluating its inputs, outputs or partial operations. |#
(define (bind-module modules module input-values path obligations ancestors completion predicates?)
  (define module-id (required module "id" "module"))
  (when (set-member? ancestors module-id)
    (error 'rhodium-formal "recursive module hierarchy at ~a" path))
  (define operations (required module "operations" "module"))
  (define environment (make-hash))
  (define memo (make-hash))
  (define active (mutable-set))
  (define instance-cache (make-hash))
  (define result-operations (hash-ref module "producers"))
  (for ([port (in-list (required module "inputs" "module"))])
    (define name (required port "name" "input port"))
    (define value-id (required port "value" "input port"))
    (unless (hash-has-key? input-values name)
      (error 'rhodium-formal "module ~a is missing input ~a" path name))
    (hash-set! environment value-id (hash-ref input-values name)))

  #| Resolve a value via its defining operation or memoized input. |#
  (define (eval-value id)
    (cond
      [(hash-has-key? environment id) ((hash-ref environment id))]
      [(hash-has-key? memo id) (hash-ref memo id)]
      [(set-member? active id)
       (error 'rhodium-formal "malformed snapshot contains recursive value dependency ~a" id)]
      [else
       (set-add! active id)
       (define operation
         (hash-ref result-operations id
                   (lambda ()
                     (error 'rhodium-formal "value ~a has no defining operation" id))))
       (define result (eval-operation operation id))
       (set-remove! active id)
       (hash-set! memo id result)
       result]))

  #| Evaluate operands in their declared order. |#
  (define (operand-values operation)
    (map eval-value (required operation "operands" "operation")))

  #| Cache the entire occurrence before any output can demand a sibling input. |#
  (define (ensure-instance operation)
    (define operation-id (required operation "id" "instance"))
    (unless (hash-has-key? instance-cache operation-id)
      (define child-id (operation-attribute operation "child_module"))
      (define child (hash-ref modules child-id))
      (define child-inputs (required child "inputs" "child module"))
      (define instance-places (required operation "places" "instance"))
      (unless (= (length child-inputs) (length instance-places))
        (error 'rhodium-formal "instance input count does not match child module"))
      (define child-values
        (for/hash ([port (in-list child-inputs)]
                   [place-id (in-list instance-places)])
          (define place (module-place module place-id))
          (values (required port "name" "child input")
                  (lambda () (eval-value (required place "driver" "instance input place"))))))
      (define instance-name (operation-attribute operation "name"))
      (define bound
        (bind-module modules child child-values (string-append path "." instance-name)
                     obligations (set-add ancestors module-id) completion predicates?))
      (define result-ids (required operation "results" "instance"))
      (define output-ports (required child "outputs" "child module"))
      (unless (= (length result-ids) (length output-ports))
        (error 'rhodium-formal "instance output count does not match child module"))
      (hash-set!
       instance-cache
       operation-id
       (occurrence
        (for/hash ([id (in-list result-ids)]
                   [port (in-list output-ports)])
          (values id (hash-ref (occurrence-outputs bound) (required port "name" "child output"))))
        (occurrence-check-domains bound))))
    (hash-ref instance-cache operation-id))

  #| Select the child output associated with this instance result. |#
  (define (eval-instance operation result-id)
    (define child (ensure-instance operation))
    ((hash-ref (occurrence-outputs child) result-id)))

  #| Interpret a supported opcode with packed Rosette bitvectors. |#
  (define (eval-operation operation result-id)
    (define opcode (required operation "opcode" "operation"))
    (define operands (operand-values operation))
    (define result-value (module-value module result-id))
    (define result-width (value-width result-value))
    (match opcode
      ["rtl.input_port"
       (error 'rhodium-formal "input value ~a was not bound" result-id)]
      ["rtl.wire"
       (define place-id (car (required operation "places" "wire")))
       (eval-value (required (module-place module place-id) "driver" "wire place"))]
      ["rtl.instance" (eval-instance operation result-id)]
      ["rtl.constant" (bv (operation-attribute operation "value") result-width)]
      ["rtl.dont_care" (completion path (hash-ref operation "id") result-width)]
      ["rtl.not"
       (if (and predicates? (= result-width 1))
           (bv-boolean (! (bveq (car operands) (bv 1 1))))
           (bvnot (car operands)))]
      ["rtl.and"
       (if (and predicates? (= result-width 1))
           (bv-boolean (&& (bveq (first operands) (bv 1 1)) (bveq (second operands) (bv 1 1))))
           (bvand (first operands) (second operands)))]
      ["rtl.or"
       (if (and predicates? (= result-width 1))
           (bv-boolean (|| (bveq (first operands) (bv 1 1)) (bveq (second operands) (bv 1 1))))
           (bvor (first operands) (second operands)))]
      ;; Explicit symbolic folds retain every operand; host short-circuit loops
      ;; must not treat a symbolic Boolean term as a concrete truth value.
      ["rtl.any"
       (bv-boolean (for/fold ([result #f]) ([operand (in-list operands)])
                     (|| result (! (bveq operand (bv 0 (bitvector-size (type-of operand))))))))]
      ["rtl.all"
       (bv-boolean (for/fold ([result #t]) ([operand (in-list operands)])
                     (&& result (bveq operand (bv -1 (bitvector-size (type-of operand)))))))]
      ["rtl.xor" (bvxor (first operands) (second operands))]
      ["rtl.add" (bvadd (first operands) (second operands))]
      ["rtl.mul" (bvmul (first operands) (second operands))]
      ["rtl.urem"
       (define divisor (second operands))
       (define validity (! (bveq divisor (bv 0 result-width))))
       (when obligations
         (set-box! obligations
                   (cons (validity-obligation validity module operation path)
                         (unbox obligations))))
       (when (concrete? divisor)
         (unless validity
           (error 'rhodium-formal "concrete unsigned remainder divisor is zero")))
       (bvurem (first operands) divisor)]
      ["rtl.sub" (bvsub (first operands) (second operands))]
      [(or "rtl.shl" "rtl.shru" "rtl.shrs")
       (define operand-ids (required operation "operands" "shift"))
       (normalize-shift opcode
                        (first operands)
                        (second operands)
                        (value-width (module-value module (first operand-ids)))
                        (value-width (module-value module (second operand-ids))))]
      ["rtl.eq" (bv-boolean (bveq (first operands) (second operands)))]
      ["rtl.ult" (bv-boolean (bvult (first operands) (second operands)))]
      ["rtl.slt" (bv-boolean (bvslt (first operands) (second operands)))]
      ["rtl.mux_lookup"
       (define selector (first operands))
       (define default (second operands))
       (define choices (drop operands 2))
       (define keys (operation-attribute operation "keys"))
       (define selector-width
         (value-width
          (module-value module (first (required operation "operands" "mux")))))
       ;; Exhaustive vector reads have no reachable default. Keep predicate
       ;; lanes Boolean throughout the selection, as in the spec interpreter.
       (define exhaustive?
         (and predicates? (= (integer-length (sub1 (length keys))) selector-width)
              (= (length keys) (arithmetic-shift 1 selector-width))
              (equal? keys (range (length keys)))))
       (cond
         [(and exhaustive? (= result-width 1))
          (bv-boolean
           (for/fold ([selected #f]) ([key (in-list keys)] [choice (in-list choices)])
             (if (bveq selector (bv key selector-width)) (bveq choice (bv 1 1)) selected)))]
         [else
          (for/fold ([selected (if exhaustive? (bv 0 result-width) default)])
                    ([key (in-list keys)] [choice (in-list choices)])
            (if (bveq selector (bv key selector-width)) choice selected))])]
      ["rtl.decode"
       (define selector (first operands))
       (define selector-id (first (required operation "operands" "decode")))
       (define selector-width (value-width (module-value module selector-id)))
       ;; Rows are disjoint. Only the selected pattern consumes the free bits,
       ;; so one word covers every possible completion on this sample.
       (define free (delay (completion path (hash-ref operation "id") result-width)))
       #| Validation guarantees that value is zero outside the care mask. |#
       (define (decode-word value care)
         (define fixed (bv value result-width))
         (if (= care (sub1 (arithmetic-shift 1 result-width)))
             fixed
             (bvor fixed (bvand (force free) (bvnot (bv care result-width))))))
       (define default (decode-word (operation-attribute operation "default_value")
                                    (operation-attribute operation "default_care")))
       (for/fold ([selected default])
                 ([row (in-list (operation-attribute operation "cases"))])
         (define input-value (first row))
         (define input-care (second row))
         (define candidate (decode-word (third row) (fourth row)))
         (if (bveq (bvand selector (bv input-care selector-width))
                   (bv input-value selector-width))
             candidate
             selected))]
      ["rtl.onehot_mux"
       (define selector (first operands))
       (define choices (rest operands))
       (define selector-id (first (required operation "operands" "one-hot mux")))
       (define selector-width (value-width (module-value module selector-id)))
       (define validity (exactly-one-bv selector selector-width))
       (when obligations
         (set-box! obligations
                   (cons (validity-obligation validity module operation path)
                         (unbox obligations))))
       (when (concrete? selector)
         (unless validity
           (error 'rhodium-formal
                  "concrete one-hot mux selector is not exactly one-hot")))
       ;; Exactly one lane is live on the separately checked domain. A choice
       ;; keeps payloads opaque to the solver, unlike an OR of masked words.
       (for/fold ([selected (first choices)])
                 ([choice (in-list (rest choices))] [index (in-naturals 1)])
         (if (bveq (extract index index selector) (bv 1 1)) choice selected))]
      ["rtl.cast" (first operands)]
      ["rtl.concat" (pack-concat operands)]
      ["rtl.extract"
       (extract (operation-attribute operation "high")
                (operation-attribute operation "low")
                (first operands))]
      ["rtl.zext" (zero-extend (first operands) (bitvector result-width))]
      ["rtl.sext" (sign-extend (first operands) (bitvector result-width))]
      ["rtl.trunc" (extract (sub1 result-width) 0 (first operands))]
      ["rtl.record_create" (pack-concat operands)]
      ["rtl.record_get"
       (define operand-id (first (required operation "operands" "record get")))
       (define record-type (required (module-value module operand-id) "type" "record value"))
       (define-values (high low)
         (record-field-range record-type (operation-attribute operation "field")))
       (extract high low (first operands))]
      ["rtl.vector_create" (pack-concat (reverse operands))]
      ["rtl.vector_get"
       (define operand-id (first (required operation "operands" "vector get")))
       (define vector-type (required (module-value module operand-id) "type" "vector value"))
       (define element-width
         (type-width (required vector-type "element_type" "vector type")))
       (define low (* (operation-attribute operation "index") element-width))
       (extract (+ low element-width -1) low (first operands))]
      [_ (error 'rhodium-formal "preflight missed unsupported opcode ~a" opcode)]))

  #| Visit every partial operation even when none of its outputs reach the top.
     Running this walk outside binding keeps it out of the dependency graph. |#
  (define (check-domains)
    (for ([operation (in-list operations)])
      (match (required operation "opcode" "operation")
        [(or "rtl.onehot_mux" "rtl.urem")
         (eval-value (first (required operation "results" "partial operation")))]
        ["rtl.instance"
         (define child (ensure-instance operation))
         ;; Check even unused pins for feedback, but only after binding the
         ;; occurrence so opposite-direction paths can resolve independently.
         (for ([id (in-list (required operation "places" "instance"))])
           (eval-value (required (module-place module id) "driver" "instance input place")))
         ((occurrence-check-domains child))
         (for ([id (in-list (required operation "results" "instance"))])
           (eval-value id))]
        [_ (void)])))

  (occurrence
   (for/hash ([port (in-list (required module "outputs" "module"))])
     (define driver (required port "driver" "output port"))
     (values (required port "name" "output port") (lambda () (eval-value driver))))
   check-domains))

#| Evaluate the top occurrence on the supplied bitvector inputs. |#
(define (interpret-top-bv index inputs [obligations #f] [completion fresh-completion] #:predicates? [predicates? #f])
  (define modules (hash-ref index "modules"))
  (define top (hash-ref modules (hash-ref index "top")))
  (define drivers
    (for/hash ([(name value) (in-hash inputs)])
      (values name (lambda () value))))
  (define root (bind-module modules top drivers (required top "name" "top module") obligations (set) completion predicates?))
  (when obligations ((occurrence-check-domains root)))
  (for/hash ([(name read-output) (in-hash (occurrence-outputs root))])
    (values name (read-output))))

#| Route mismatched concrete interfaces through the public diagnostic boundary. |#
(define (check-interface left right) (check_interface left right reject-diagnostic))

#| Complete a solver value and decode it as a packed natural for replay. |#
(define (model-natural value solution)
  (define evaluated (evaluate value solution))
  (if (concrete? evaluated)
      (bitvector->natural evaluated)
      0))

#| Ask Rosette for a model satisfying the supplied formula. |#
(define (default-solve query)
  (solve (assert query)))

#| Allocate an independent bitvector of the declared width for each top input. |#
(define (make-symbolic-inputs input-ports)
  (for/hash ([port (in-list input-ports)])
    (define name (required port "name" "input port"))
    (define width (type-width (required port "type" "input port")))
    (values name (constant (gensym (string-append "rhodium_" name "_"))
                           (bitvector width)))))

#| Conjoin all explicit input constraints over the shared symbolic sample. |#
(define (make-assumption-formula assumptions input-map symbolic-inputs)
  (for/fold ([result #t]) ([entry (in-list assumptions)])
    (define name (required entry "port" "formal input assumption"))
    (define width
      (type-width (required (hash-ref input-map name) "type" "input port")))
    (define input (hash-ref symbolic-inputs name))
    (define term
      (match (required entry "kind" "formal assumption")
        ["input_pattern"
         (define value (required entry "value" "formal input assumption"))
         (define care (required entry "care" "formal input assumption"))
         (bveq (bvand input (bv care width)) (bv value width))]
        ["onehot" (exactly-one-bv input width)]))
    (&& result term)))

#| Materialize a complete ordered assignment for a solver counterexample. |#
(define (model-assignments input-ports symbolic-inputs solution)
  (for/list ([port (in-list input-ports)])
    (define name (required port "name" "input port"))
    (hash "port" name
          "type" (required port "type" "input port")
          "value" (model-natural (hash-ref symbolic-inputs name) solution))))

#| Rebuild typed bitvectors from the packed replay assignment. |#
(define (assignments->inputs assignments input-map)
  (for/hash ([entry (in-list assignments)])
    (define name (required entry "port" "formal assignment"))
    (define port (hash-ref input-map name))
    (values name
            (bv (required entry "value" "formal assignment")
                (type-width (required port "type" "input port"))))))

#| Normalize missing differences to an empty list in non-witness results. |#
(define (make-equivalence-result status message inputs differences diagnostic)
  (formal-engine-result status message inputs (or differences '()) diagnostic '()))

#| Establish feasibility and partial-operation domains before solving the mismatch. |#
(define (solve-under-contract top assumptions assumption obligations solve-query
                              goal unsat-status sat-result make-result)
  #| Attach solver uncertainty to the relevant obligation or top module. |#
  (define (unknown-result message [obligation #f])
    (make-result
     "unknown" message '() #f
     (if obligation
         (diagnostic (validity-obligation-module obligation)
                     (validity-obligation-operation obligation)
                     message
                     (validity-obligation-path obligation))
         (diagnostic top #f message))))
  #| Classify the mismatch query and replay any satisfying assignment. |#
  (define (solve-goal)
    (define solution (solve-query (&& assumption goal)))
    (cond
      [(unsat? solution) (make-result unsat-status #f '() #f #f)]
      [(sat? solution) (sat-result solution)]
      [else (unknown-result "Rosette solver returned an unknown result")]))
  #| Prove each partial-operation precondition under the input assumptions. |#
  (define (check-validity remaining)
    (cond
      [(null? remaining) (solve-goal)]
      [else
       (define obligation (first remaining))
       (define proof
         (solve-query (&& assumption (! (validity-obligation-condition obligation)))))
       (cond
         [(unsat? proof) (check-validity (rest remaining))]
         [(sat? proof)
          (define message
            (if (equal? (required (validity-obligation-operation obligation) "opcode") "rtl.urem")
                "formal assumptions do not prove rtl.urem divisor is nonzero"
                "formal assumptions do not prove rtl.onehot_mux selector is exactly one-hot"))
          (make-result
           "unsupported" message '() #f
           (diagnostic (validity-obligation-module obligation)
                       (validity-obligation-operation obligation)
                       message
                       (validity-obligation-path obligation)))]
         [else
          (unknown-result
           "Rosette solver returned an unknown result while proving operation validity"
           obligation)])]))
  (if (null? assumptions)
      (check-validity obligations)
      (let ([feasibility (solve-query assumption)])
        (cond
          [(unsat? feasibility)
           (define message "formal assumptions are unsatisfiable")
           (make-result "vacuous" message '() #f (diagnostic top #f message))]
          [(sat? feasibility) (check-validity obligations)]
          [else
           (unknown-result
            "Rosette solver returned an unknown result while checking formal assumptions")]))))

#| Interpret both designs on shared inputs and solve for a differing output. |#
(define (run-equivalence-query left-index right-index assumptions solve-query left-top left-inputs left-outputs)
  (define symbolic-inputs (make-symbolic-inputs left-inputs))
  (define obligations (box '()))
  (define choices (make-hash))
  #| Key each synthesis choice by side and occurrence so concrete replay does
     not depend on the evaluator visiting expressions in symbolic order. |#
  (define (record-choice side)
    (lambda (path id width)
      (define key (list side path id))
      (when (hash-has-key? choices key) (error 'rhodium-formal "ambiguous synthesis choice ~a" key))
      (define term (fresh-completion path id width))
      (hash-set! choices key term)
      term))
  (define left-values (interpret-top-bv left-index symbolic-inputs obligations (record-choice "left")))
  (define right-values (interpret-top-bv right-index symbolic-inputs obligations (record-choice "right")))
  (define ordered-obligations (reverse (unbox obligations)))
  (define mismatches
    (for/list ([port (in-list left-outputs)])
      (define name (required port "name" "output port"))
      (! (bveq (hash-ref left-values name) (hash-ref right-values name)))))
  (define mismatch
    (for/fold ([result #f]) ([term (in-list mismatches)]) (|| result term)))
  (define input-map (port-map left-inputs))
  (define assumption (make-assumption-formula assumptions input-map symbolic-inputs))
  #| Replay the same complete assignment on both sides and record differences. |#
  (define (counterexample-result solution)
    (define assignments (model-assignments left-inputs symbolic-inputs solution))
    (define concrete-inputs (assignments->inputs assignments input-map))
    (define witness (for/hash ([(key term) choices]) (values key (model-natural term solution))))
    (define concrete-left-values (interpret-top-bv left-index concrete-inputs #f (replay-choice witness "left")))
    (define concrete-right-values (interpret-top-bv right-index concrete-inputs #f (replay-choice witness "right")))
    (define differences
      (for/list ([port (in-list left-outputs)]
                 #:when
                 (let* ([name (required port "name" "output port")]
                        [left (bitvector->natural (hash-ref concrete-left-values name))]
                        [right (bitvector->natural (hash-ref concrete-right-values name))])
                   (not (= left right))))
        (define name (required port "name" "output port"))
        (hash "port" name
              "type" (required port "type" "output port")
              "left" (bitvector->natural (hash-ref concrete-left-values name))
              "right" (bitvector->natural (hash-ref concrete-right-values name)))))
    (when (null? differences) (error 'rhodium-formal "counterexample did not reproduce"))
    (formal-engine-result "counterexample" #f assignments differences #f
      (for/list ([(key value) witness])
        (hash "side" (first key) "path" (second key) "id" (third key) "value" value))))
  (solve-under-contract left-top assumptions assumption ordered-obligations solve-query
                        mismatch "equivalent" counterexample-result make-equivalence-result))

#| Isolate solver state per equivalence query and report unsupported IR separately. |#
(define (check_equivalent_snapshots left-snapshot right-snapshot [assumptions '()]
                                    #:solve [solve-query default-solve])
  (with-handlers ([exn:fail:formal:unsupported?
                   (lambda (exception)
                     (formal-engine-result
                      "unsupported"
                      (exn-message exception)
                      '()
                      '()
                      (exn:fail:formal:unsupported-diagnostic exception) '()))])
    ;; Keep fail-closed preflight outside Rosette's verification-condition
    ;; exception wrapper so unsupported IR remains a typed formal result.
    (define left-index (validate-and-index left-snapshot))
    (define right-index (validate-and-index right-snapshot))
    (define-values (left-top left-inputs left-outputs
                              _right-inputs _right-outputs)
      (check-interface left-index right-index))
    (validate-assumptions assumptions left-inputs)
    (define isolated
      (with-terms '()
        (with-vc vc-true
          (run-equivalence-query left-index right-index assumptions solve-query left-top left-inputs left-outputs))))
    (cond
      [(normal? isolated) (result-value isolated)]
      [else (raise (result-value isolated))])))

#| Reproduce free bits from the chosen side of a solver witness. |#
(define (replay-choice witness side)
  (lambda (path id width) (bv (hash-ref witness (list side path id)) width)))

#| Use rsim completion for concrete inputs unless replaying a specific counterexample. |#
(define (interpret_snapshot snapshot concrete-inputs #:choices [choices #f] #:side [side "left"])
  (define completion
    (if choices
        (replay-choice
         (for/hash ([c choices])
           (values (list (hash-ref c "side") (hash-ref c "path") (hash-ref c "id")) (hash-ref c "value")))
         side)
        zero-completion))
  (define index (validate-and-index snapshot))
  (define-values (_top inputs _outputs) (interfaces index))
  (define bitvector-inputs
    (for/hash ([port (in-list inputs)])
      (define name (required port "name" "input port"))
      (define width (type-width (required port "type" "input port")))
      (define value
        (hash-ref concrete-inputs name
                  (lambda () (error 'rhodium-formal "missing concrete input ~a" name))))
      (values name (if (bitvector? value) value (bv value width)))))
  (for/hash ([(name value) (in-hash (interpret-top-bv index bitvector-inputs #f completion))])
    (values name (bitvector->natural value))))

#| Adapt concrete single-clock lowering diagnostics to the engine's result protocol. |#
(define (prepare_transition_snapshot snapshot clock #:watch-sync? [watch? #f])
  (plan:prepare_transition_snapshot snapshot clock reject-diagnostic watch?))

#| Expose independently named state slots for each register occurrence. |#
(define (transition_registers plan) (hash-ref plan "registers"))

#| Allocate fresh bitvectors using the widths of the named descriptors. |#
(define (symbolic-transition-bindings descriptors)
  (for/hash ([entry (in-list descriptors)])
    (define-symbolic* value (bitvector (type-width (hash-ref entry "type"))))
    (values (hash-ref entry "name") value)))

;; Every register, resettable or not, starts independently unconstrained. Reset
;; values enter only through an actual transition with sampled reset asserted.
#| Allocate unconstrained initial state, including for resettable registers. |#
(define (symbolic_transition_state plan)
  (symbolic-transition-bindings (transition_registers plan)))

#| Allocate a fresh non-clock input sample for one edge. |#
(define (symbolic_transition_inputs plan)
  (symbolic-transition-bindings (hash-ref plan "inputs")))

#| Check exact keys and widths before binding a concrete or symbolic sample. |#
(define (packed-bindings descriptors assignments kind [key "input"] [who 'step_transition])
  (unless (and (hash? assignments)
               (equal? (list->set (hash-keys assignments))
                       (list->set (map (lambda (d) (hash-ref d "name")) descriptors))))
    (error who "~a must assign exactly the declared names" kind))
  (for/hash ([entry (in-list descriptors)])
    (define name (hash-ref entry "name"))
    (define width (type-width (hash-ref entry "type")))
    (define raw (hash-ref assignments name))
    (define value
      (cond
        [(and (concrete? raw) (exact-integer? raw))
         (unless (<= 0 raw (sub1 (arithmetic-shift 1 width)))
           (error who "~a ~a does not fit its packed width" kind name))
         (bv raw width)]
        [(equal? (type-of raw) (bitvector width)) raw]
        [else (error who "~a ~a requires an exact-width bitvector or packed natural" kind name)]))
    (values (hash-ref entry key) value)))

#| Preserve source identity for every partial operation, including unused ones in child modules. |#
(define (domain-obligations collected)
  (for/list ([obligation (in-list (reverse (unbox collected)))])
    (hash "kind" "domain" "condition" (validity-obligation-condition obligation)
          "diagnostic" (diagnostic (validity-obligation-module obligation)
                                   (validity-obligation-operation obligation)
                                   "partial operation requires a valid domain on this sampled edge"
                                   (validity-obligation-path obligation)))))

#| Sample a clockless RTL hierarchy with exact pins and return outputs plus domain obligations.
   Combinational preflight rejects state and effects; no dummy clock or reset is introduced. |#
(define (combinational_sample snapshot inputs #:rsim? [rsim? #f])
  (define index (validate-and-index snapshot))
  (define-values (_top ports _outputs) (interfaces index))
  (define pins (packed-bindings ports inputs "inputs" "name" 'combinational_sample))
  (define collected (box '()))
  (define outputs (interpret-top-bv index pins collected (if rsim? zero-completion fresh-completion)))
  (transition-step outputs (hash) (domain-obligations collected)))

#| Observe pre-edge outputs and compute next state. A relational caller may couple
   unspecified samples across designs; ordinary steps allocate independent fresh values. |#
(define (step_transition plan state inputs #:unknowns [choices #f] #:watch [watch #f])
  (define state-inputs (packed-bindings (transition_registers plan) state "state"))
  (define data-inputs (packed-bindings (hash-ref plan "inputs") inputs "inputs"))
  (define unknowns (hash-ref plan "unknowns" '()))
  (define samples (if choices (packed-bindings unknowns choices "unspecified samples" "name")
                      (symbolic-transition-bindings unknowns)))
  (define port-inputs
    (for/fold ([result (for/fold ([r state-inputs]) ([(k v) (in-hash samples)])
                         (hash-set r k v))]) ([(key value) (in-hash data-inputs)])
      (hash-set result key value)))
  (define all-inputs
    (for/fold ([ports port-inputs]) ([w (hash-ref plan "watches" '())])
      (define index (watch (hash-ref w "depth")))
      (unless ((bitvector (type-width (hash-ref w "type"))) index)
        (error 'step_transition "watched address width differs from memory port"))
      (hash-set ports (hash-ref w "name") index)))
  (define obligations (box '()))
  ;; Clocked refinement compares decoded transition enables against logical
  ;; spec predicates. Leave combinational packed-output proofs in bitvector form.
  (define observed (interpret-top-bv (hash-ref plan "index") all-inputs obligations #:predicates? #t))
  #| Translate synthetic port names back to externally identified results. |#
  (define (project descriptors field)
    (for/hash ([entry (in-list descriptors)])
      (values (hash-ref entry "name") (hash-ref observed (hash-ref entry field)))))
  (transition-step
   (project (hash-ref plan "outputs") "output")
   (project (transition_registers plan) "next")
   (append
    (domain-obligations obligations)
    (for/list ([site (in-list (hash-ref plan "assertions"))])
      (match-define (list condition reset guard)
        (map (lambda (tap) (bveq (hash-ref observed tap) (bv 1 1))) (hash-ref site "taps")))
      (hash "kind" "assertion" "label" (hash-ref site "label") "diagnostic" (hash-ref site "diagnostic")
            "condition" (=> (&& guard (! reset)) condition))))))

(define transition_step_outputs transition-step-outputs)
(define transition_step_state transition-step-state)
(define transition_step_obligations transition-step-obligations)
#| Conjoin domain and active assertion obligations without assuming or proving them. |#
(define (transition_step_validity step)
  (for/fold ([valid #t]) ([obligation (in-list (transition-step-obligations step))])
    (&& valid (hash-ref obligation "condition"))))
