#lang rosette
#| Checks stuttering pin traces and symbolic event batches against sealed contracts. |#
;; SPDX-License-Identifier: Apache-2.0
(require racket/match (only-in racket/base [equal? structural=?] [memq same-member])
         "proof.rkt" "rtl-boundary.rhm"
         (only-in "../rhodium/formal/snapshot.rhm" cut_snapshot)
         (only-in "../rhodium/formal/port-types.rhm" leaf_layout)
         (only-in "../rhodium/formal/refinement.rkt" unpack-pins check-refinement-phase!)
         (only-in "../rhodium/formal/spec.rhm" spec_snapshot)
         (only-in "../rhodium/formal/transaction-induction.rkt" equivalent-value?)
         "../rhodium/formal/engine.rkt" "../rhodium/formal/spec-engine.rkt")
(provide prove-traces check-event-trace)

#| A trace result is intentionally not a seal for arbitrary traffic. |#
(struct trace-theorem (top cases))

#| Different idle histories often produce the same Rosette term. Cache only
   definite satisfiability answers for this case, never models or evidence. |#
(define (make-trace-checks query)
  (define answers (make-hasheq))
  #| A formula alone identifies the query only in an unconstrained context. |#
  (define (possible? formula [label #f])
    (unless (structural=? (vc) vc-true)
      (error 'prove-design "unexpected ambient verification condition"))
    (cond
      [(concrete? formula) formula]
      [else
       (hash-ref! answers formula
         (lambda ()
           (define answer (query formula))
           (cond [(sat? answer) #t]
                 [(unsat? answer) #f]
                 [label (error 'prove-design "unknown trace verdict: ~a" label)]
                 [else (error 'prove-design "unknown trace feasibility")])))]))
  #| Validity asks whether the negated claim has a counterexample. Keep the
     diagnostic at the use site even if this formula was queried earlier. |#
  (define (establish claim label)
    (when (possible? (! claim) label)
      (error 'prove-design "trace theorem failed: ~a" label)))
  (values possible? establish))

(module+ test
  (require rackunit)
  (define-symbolic bit boolean?)
  (define-symbolic word (bitvector 4))
  (test-case "one answer per formula and case, with validity checked at the opposite polarity"
    (define calls 0)
    #| Count real queries, including those that find no model. |#
    (define (ask p)
      (set! calls (add1 calls))
      (solve (assert p)))
    (define impossible (bveq (bvmul word word) (bv 3 4)))
    (for ([i '(1 2)])
      (define-values (possible? establish) (make-trace-checks ask))
      (check-true (possible? bit))
      (check-true (possible? bit))
      (check-false (possible? impossible))
      (establish (! impossible) "no square")
      (check-exn #rx"trace theorem failed: opposite" (lambda () (establish (! bit) "opposite")))
      (check-exn #rx"trace theorem failed: universal" (lambda () (establish bit "universal")))
      (check-equal? calls (* 3 i))))
  (test-case "an unknown answer cannot prune an alternative or prove a claim"
    (define-values (possible? establish) (make-trace-checks (lambda (_) (unknown))))
    (check-exn #rx"unknown trace feasibility" (lambda () (possible? bit)))
    (check-exn #rx"unknown trace verdict: terminal" (lambda () (establish (! bit) "terminal")))))

#| Convert a logical pin value to its exact physical representation. |#
(define (pack v) (if (boolean? v) (if v (bv 1 1) (bv 0 1)) v))

#| Step only the sealed pin machine for direct assertions. A real parent additionally steps its RTL. |#
(define (prove-traces top site child evidence view cases)
  (define-values (initial advance) (transaction-pin-machine evidence child view))
  (define plan (and site (prepare_transition_snapshot (cut_snapshot top (hash site child)) "clock")))
  (define prefix (if site (string-append "@" site ".") ""))
  (match-define (list il ol) (leaf_layout child (interface_prefixes child)))
  (match-define (list _ it ot) (clocked_pin_schema child))
  #| Decode child samples from the drivers on this occurrence, not from the client recipe. |#
  (define (decode layout types raw)
    (for/hash ([(k v) (unpack-pins layout (for/hash ([p (hash-keys layout)])
                                             (values p (hash-ref raw (string-append prefix p)))))])
      (values k (if (equal? (hash-ref types k) '("bool")) (bveq v (bv 1 1)) v))))
  (for ([c cases])
    (match-define (list reset wait rows last expect witness) c)
    (define-values (possible? establish) (make-trace-checks (lambda (p) (solve (assert p)))))
    (define symbols (fresh-fields (hash-ref reset "inputs")))
    #| Check all expression domains, independently of the child's response constraints. |#
    (define (evaluate-row m)
      (define e (spec-edge-at m (hash) symbols))
      (establish (edge-defined e) "undefined trace expression")
      (for/hash ([(k o) (edge-outputs e)]) (values k (observation-value o))))
    #| Drive a complete sample on the physical pins of the cut wrapper. |#
    (define (pins m) (for/hash ([(k v) (evaluate-row m)]) (values k (pack v))))
    (define start (pins reset))
    (establish (bveq (hash-ref start "reset") (bv 1 1)) "initial edge must reset the cut")
    (define idle (pins wait))
    (define expected (pins expect))
    (define terminal-domain #f)
    #| For each feasible child alternative, preserve both its opaque cursor and local RTL state. |#
    (define (step world inputs [terminal? #f])
      (define edge (and plan (step_transition plan (cdr world) inputs)))
      (when edge (establish (transition_step_validity edge) "parent RTL edge"))
      (define-values (admitted alternatives)
        (advance (car world) (decode il it (if edge (transition_step_outputs edge) inputs)) (decode ol ot inputs)))
      (establish admitted "requester premise")
      (for/list ([a alternatives] #:when (possible? (car a)))
        (define next (and edge (transition_step_state edge)))
        (cond [terminal?
               (set! terminal-domain (|| terminal-domain (car a)))
               (cond [plan
                      (define post (step_transition plan next idle))
                      (establish (=> (car a) (transition_step_validity post)) "post-edge RTL domain")
                      (for ([(k v) expected])
                        (establish (=> (car a) (bveq (hash-ref (transition_step_outputs post) k) v)) k))]
                     [else (establish (=> (car a) (bveq (hash-ref expected "terminal") (bv 1 1)))
                                      "terminal predicate")])]
              [else (establish (car a) "data-dependent nonterminal alternative is not supported")])
        (cons (cdr a) next)))
    #| Reach a structural fixed point, or reject; never pass a theorem on a truncated search. |#
    (define (closure worlds)
      (let loop ([todo worlds] [seen '()])
        (cond [(null? todo) seen]
              [(member (car todo) seen structural=?) (loop (cdr todo) seen)]
              [(>= (length seen) 1024) (error 'prove-design "trace idle closure did not converge within 1024 states")]
              [else (loop (append (step (car todo) idle) (cdr todo)) (cons (car todo) seen))])))
    (define worlds
      (for/fold ([ws (step (cons initial (and plan (symbolic_transition_state plan))) start)]) ([m rows])
        (define row (pins m))
        (define next (remove-duplicates (append-map (lambda (w) (step w row)) (closure ws)) structural=?))
        (when (null? next) (error 'prove-design "infeasible trace prefix"))
        next))
    (define terminal (pins last))
    (for ([w (closure worlds)]) (step w terminal #t))
    ;; A witness assigns response symbols as functions of the remaining universal inputs.
    ;; Forbid self/cross dependencies: an impossible antecedent must never certify feasibility.
    (define assignments (evaluate-row witness))
    (define bound (map (lambda (k) (hash-ref symbols k)) (hash-keys assignments)))
    (for ([v (hash-values assignments)])
      (when (ormap (lambda (x) (same-member x bound)) (symbolics v))
        (error 'prove-design "a trace witness depends on a witnessed symbol")))
    (define domain (for/fold ([p #t]) ([(k v) assignments]) (&& p (equal? (hash-ref symbols k) v))))
    (establish (=> domain terminal-domain) "terminal witness is not feasible for every input"))
  (trace-theorem top (length cases)))

#| Compare monitor behavior on arbitrary event batches, including impossible RTL
   samples. A rejected prefix cannot justify another row. Demand a feasible
   prefix at every step, independently of the current verdict and history. |#
(define (check-event-trace evidence view rows)
  (unless (pair? rows) (error 'check "empty monitor trace"))
  (define-values (_sampler monitor _ins _outs) (transaction_parts view))
  (define model (spec_snapshot monitor))
  (define inputs (fresh-fields (hash-ref (car rows) "inputs")))
  (for/fold ([state (spec-initial-state model)] [prefix #t]) ([m rows] [i (in-naturals)])
    (define row (spec-edge-at m (hash) inputs))
    (define expected (edge-outputs row))
    (define-values (allowed next) (transaction-step evidence view state (edge-events row)))
    (check-refinement-phase! (format "event-trace/~a" i) prefix
      (list* (cons 'defined (&& (edge-legal row) (edge-defined row)))
             (cons 'allowed (equal? allowed (observation-value (hash-ref expected "@allowed"))))
             (for/list ([(k v) (hash-remove expected "@allowed")])
               (cons k (=> allowed (equivalent-value? (observation-value v) (hash-ref next k)))))))
    (values next (&& prefix allowed)))
  (void))
