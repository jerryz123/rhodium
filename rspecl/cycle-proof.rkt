#lang rosette
#| Checks synchronous RSPECL cycle models against RTL cuts and certified child transitions. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match racket/list (only-in racket/base [eq? same?] [equal? identical?])
         (only-in rosette/base/core/polymorphic ite)
         (only-in rosette/base/core/term expression with-terms)
         "rtl-boundary.rhm" "../rhodium/formal/engine.rkt" "../rhodium/formal/spec-engine.rkt"
         (only-in "../rhodium/formal/spec.rhm" spec_snapshot)
         (only-in "../rhodium/formal/snapshot.rhm" cut_snapshot)
         (only-in "../rhodium/formal/refinement.rkt" check-refinement-phase!))
(provide prove-cycle checked-cycle typed)

(struct certificate (definition constructor model))

#| A cycle cut substitutes the exact proved transition, not a caller-supplied model. |#
(define (checked-cycle child constructor evidence)
  (unless (and (certificate? evidence) (certificate-model evidence)
               (same? child (certificate-definition evidence))
               (same? constructor (certificate-constructor evidence)))
    (error 'cycle "wrong cycle evidence for child"))
  evidence)

#| A Bool pin is distinct from a one-bit packed word. |#
(define (typed sort v)
  (match sort
    [(list "bool") (cond [(boolean? v) v] [((bitvector 1) v) (bveq v (bv 1 1))]
                         [else (error 'prove-design "expected Boolean pin or register")])]
    [(list "bits" w) (unless ((bitvector w) v) (error 'cycle "expected ~a bits" w)) v]))

#| Preserve bitvector widths when a child offer drives a physical cut input. |#
(define (packed v) (if (boolean? v) (if v (bv 1 1) (bv 0 1)) v))

#| Use host iteration, never host short-circuiting on a symbolic equality. |#
(define (all xs) (foldl (lambda (x y) (&& x y)) #t xs))

#| Prefix child fields by occurrence, leaving repeated specializations independent. |#
(define (field site name) (string-append site "." name))

#| Settle state-only child offers before executing the parent drivers. |#
(define (compose top children)
  (define defs (for/hash ([(k c) children]) (values k (certificate-definition c))))
  (define plan (prepare_transition_snapshot (cut_snapshot top defs) "clock"))
  (define prefix (string-append (first (describe_definition top)) "."))
  (define old (symbolic_transition_state plan))
  (define pins (symbolic_transition_inputs plan))
  (define states
    (for/hash ([(site c) children]) (values site (symbolic-spec-state (certificate-model c)))))
  (define inputs
    (for/fold ([h pins]) ([(site c) children])
      (define model (certificate-model c))
      (define-values (offers ok) (spec-offers-at model (hash-ref states site) (hash)))
      (unless (identical? ok #t)
        (error 'cycle "child offers must be total"))
      (for/fold ([h h]) ([(name obs) offers])
        (unless (identical? (observation-care obs) #t) (error 'cycle "conditional child offer"))
        (hash-set h (field (string-append "@" site) name) (packed (observation-value obs))))))
  (define step (step_transition plan old inputs))
  (define outputs (transition_step_outputs step))
  (define after
    (for/hash ([(site c) children])
      (define model (certificate-model c))
      (define ci (for/hash ([(name sort) (hash-ref model "inputs")])
                   (values name (typed sort (hash-ref outputs (field (string-append "@" site) name))))))
      (define e (spec-edge-at model (hash-ref states site) ci))
      (unless (identical? (edge-defined e) #t) (error 'cycle "partial child update"))
      (values site (edge-next e))))
  #| Preserve direct instance names in the abstract machine. |#
  (define (join local nested)
    (for*/fold ([h (for/hash ([(name v) local]) (values (substring name (string-length prefix)) v))])
               ([(site state) nested] [(name v) state])
      (define key (field site name))
      (when (hash-has-key? h key) (error 'cycle "duplicate state ~a" key))
      (hash-set h key v)))
  (values pins outputs (join old states) (join (transition_step_state step) after)
          (transition_step_obligations step)))

#| No symbolic terms escape a proof: only the checked, solver-neutral snapshot is reusable. |#
(define (prove-cycle top constructor reference mapping invariants history interval children)
  (define model (spec_snapshot reference))
  (define-values (_root ins outs) (apply values (clocked_pin_schema top)))
  (define observations (hash-ref model "outputs"))
  (unless (and (identical? ins (hash-ref model "inputs"))
               (= (hash-count outs) (hash-count observations))
               (for/and ([(k sort) outs])
                 (identical? sort (second (second (hash-ref observations k)))))
               (zero? (hash-count (hash-ref model "assumptions"))))
    (error 'cycle "expected complete pin signature and unconditional cycle model"))
  (with-terms '()
    (let-values ([(pins outputs old after obligations) (compose top children)])
      (cond
        [interval
         (unless (hash-empty? mapping) (error 'cycle "interval uses boundary invariants, not mappings"))
         (prove-interval interval invariants history model pins outputs old after obligations)
         (certificate top constructor #f)]
        [else
         (unless (and (hash-empty? invariants) (hash-empty? history))
           (error 'cycle "invariants and history require an interval"))
         (prove-projection mapping model pins outputs old after obligations)
         (certificate top constructor model)]))))

#| Prove the state projection commutes with the transition for every old register value. |#
(define (prove-projection mapping model pins outputs old after obligations)
  (define schema (hash-ref model "state"))
  (unless (= (hash-count mapping) (hash-count schema)) (error 'cycle "expected a mapping for every state field"))
  (define inputs (for/hash ([(k t) (hash-ref model "inputs")]) (values k (typed t (hash-ref pins k)))))
  #| Mappings are checked on both sides of the same physical edge. |#
  (define (project fields)
    (for/hash ([(k sort) schema]) (values k (typed sort (hash-ref fields (hash-ref mapping k))))))
  (define ok (all (map (lambda (o) (hash-ref o "condition")) obligations)))
  (define e (spec-edge-at model (project old) inputs))
  (define post (project after))
  (check-refinement-phase! 'cycle #t
    (list (cons 'defined (&& ok (edge-defined e)))
          (cons 'outputs (all (for/list ([(k o) (edge-outputs e)])
                                (&& (observation-care o) (bveq (packed (observation-value o)) (hash-ref outputs k))))))
          (cons 'update (all (for/list ([(k v) (edge-next e)]) (equal? v (hash-ref post k)))))))
  (check-refinement-phase! 'reset (hash-ref inputs "reset")
    (list (cons 'initial
                (all (for/list ([(k v) (hash-ref model "initial")] #:unless (eq? v 'arbitrary))
                       (define x (hash-ref post k))
                       (equal? x (if (boolean? v) v (bv v (type-of x))))))))))

#| Replay only the demanded cone of a checked symbolic edge. A false enable
   should not construct a multiplier, nor a disabled observation's payload. |#
(define (substitution env)
  (define cache (make-hasheq))
  #| Memoize shared subexpressions only for this assignment of one edge's free variables. |#
  (define (run x)
    (cond [(constant? x) (hash-ref env x)]
          [(expression? x)
           (hash-ref! cache x
             (lambda ()
               (match x
                 [(expression (== ite) p a b)
                  (define g (run p))
                  (cond [(identical? g #t) (run a)] [(identical? g #f) (run b)]
                        [else (ite g (run a) (run b))])]
                 [(expression op args ...) (apply op (map run args))])))]
          [else x]))
  run)

#| Materialize a concrete boundary hint at the actual register width. |#
(define (boundary-value x v)
  (cond [(and (boolean? x) (boolean? v)) v]
        [(and (bv? x) (exact-nonnegative-integer? v)
              (< v (expt 2 (bitvector-size (type-of x))))) (bv v (type-of x))]
        [else (error 'cycle "ill-typed invariant value ~a" v)]))

#| Prove a repeatable interval, including idle, arbitrary reset and every
   pre-edge observation. Only a checked legal-event/assertion pair filters inputs. |#
(define (prove-interval interval invariants history model pins outputs old after obligations)
  (define inputs (fresh-fields (hash-ref model "inputs")))
  #| Drive the RTL pins from the same independent sample as the reference. |#
  (define (instantiate env)
    (for ([(k x) inputs]) (hash-set! env (hash-ref pins k) (packed (hash-ref env x))))
    (substitution env))
  (match-define (list control length legal) interval)
  (unless (and (exact-positive-integer? length) (boolean? (hash-ref inputs control))
               (not (equal? control "reset")))
    (error 'cycle "expected a Boolean control and positive interval"))
  (define reset (hash-ref inputs "reset"))
  (define start (hash-ref inputs control))
  (define abstract (symbolic-spec-state model))
  (define ref (spec-edge-at model abstract inputs))
  (define admission (observation-care (hash-ref (edge-events ref) legal)))
  (define env (make-hasheq))
  #| Resolve each typed boundary constraint once; like-named registers and states are distinct. |#
  (define (resolve key pre post)
    (match key
      [(regexp #rx"^rtl:(.+)$" (list _ k)) (hash-ref pre k)]
      [(regexp #rx"^spec:(.+)$" (list _ k)) (hash-ref post k)]))
  (define boundary
    (for/hasheq ([(k v) invariants])
      (define reg (resolve k old abstract))
      (values reg (boundary-value reg v))))
  #| Structural identity discharges common datapath equalities without bit blasting. |#
  (define (require-true label value)
    (unless (identical? value #t)
      (check-refinement-phase! 'interval #t (list (cons label value)))))
  #| Every way back to the cut must re-establish all declared facts. |#
  (define (check-boundary run)
    (for ([(k v) invariants])
      (require-true k (equal? (run (resolve k after (edge-next ref)))
                              (hash-ref boundary (resolve k old abstract))))))
  #| A false observation guard leaves the physical payload unconstrained. |#
  (define (check-outputs run)
    (for ([(k obs) (edge-outputs ref)])
      (define care (run (observation-care obs)))
      (unless (identical? care #f)
        (require-true k (=> care (equal? (run (hash-ref outputs k))
                                         (packed (run (observation-value obs)))))))))
  (define assertions
    (all (for/list ([o obligations] #:when (equal? (hash-ref o "kind") "assertion"))
           (hash-ref o "condition"))))
  (define domains
    (all (for/list ([o obligations] #:unless (equal? (hash-ref o "kind") "assertion"))
           (hash-ref o "condition"))))
  #| Check both accepted and rejected control values; never assume away an assertion. |#
  (define (check-step run)
    (require-true 'defined (&& (run domains) (run (edge-defined ref))))
    (require-true 'admission (equal? (run admission) (run assertions))))
  ;; Use disjoint symbolic pre-state variables for the model and implementation.
  (for ([v (append (hash-values old) (hash-values abstract) (hash-values inputs))])
    (unless (constant? v) (error 'cycle "expected independent packed state and input symbols"))
    (hash-set! env v v))
  (hash-set! env reset #t)
  (define reset-run (instantiate env))
  (check-step reset-run)
  (require-true 'reset (reset-run admission))
  (check-boundary reset-run)
  (for ([(k v) (hash-ref model "initial")] #:unless (eq? v 'arbitrary))
    (require-true k (equal? (boundary-value (hash-ref abstract k) v)
                            (reset-run (hash-ref (edge-next ref) k)))))
  ;; At the cut the previous result may be present. Observe it on arrival,
  ;; then forget data only when its next-state behavior is independent of it.
  #| Commit both transitions simultaneously and observe with a fresh, unrestricted next sample. |#
  (define (advance run)
    (define next (make-hasheq))
    (for ([(k v) after]) (hash-set! next (hash-ref old k) (run v)))
    (for ([(k v) (edge-next ref)]) (hash-set! next (hash-ref abstract k) (run v)))
    (for ([(k v) (fresh-fields (hash-ref model "inputs"))]) (hash-set! next (hash-ref inputs k) v))
    (check-outputs (instantiate next))
    next)
  (void (advance reset-run))
  (for ([(k v) boundary]) (hash-set! env k v))
  (hash-set! env reset #f)
  (hash-set! env start #f)
  (define idle (instantiate env))
  (check-step idle)
  (require-true 'idle (idle admission))
  (check-boundary idle)
  (void (advance idle))
  ;; Save only the delayed reference fields, not an entire trace of RTL states.
  (define taps
    (for/list ([(key hint) history])
      (match-define (list name delay) hint)
      (unless (and (exact-nonnegative-integer? delay) (< delay length))
        (error 'cycle "history delay must be within the interval"))
      (list key (hash-ref old key) (hash-ref abstract name) (make-vector (add1 delay) #f))))
  #| The first post-edge sample is due after delay more edges. Before then
     a resetless register can still hold data from an unrelated interval. |#
  (define (check-history t)
    (for ([tap taps])
      (match-define (list key actual expected samples) tap)
      (define n (vector-length samples))
      (vector-set! samples (modulo t n) (hash-ref env expected))
      (when (>= (add1 t) n)
        (define past (vector-ref samples (modulo (add1 t) n)))
        (define now (hash-ref env actual))
        (unless (same? now past)
          (require-true key (equal? (packed now) (packed past)))))))
  (for ([t (in-range length)])
    (hash-set! env start #t)
    (define yes (instantiate env))
    (define enabled (yes admission))
    (check-step yes)
    (unless (boolean? enabled) (error 'cycle "invalid schedule"))
    (cond [(zero? t) (require-true 'start enabled)]
          [else
           (hash-set! env start #f)
           (define no (instantiate env))
           (check-step no)
           (require-true 'schedule (equal? (! enabled) (no admission)))])
    (unless (concrete? enabled) (error 'cycle "schedule depends on symbolic payload"))
    (hash-set! env start enabled)
    (define run (instantiate env))
    (when (= (add1 t) length) (check-boundary run))
    (set! env (advance run))
    (check-history t)
    (hash-set! env reset #f))
  (check-refinement-phase! 'interval #t '()))
