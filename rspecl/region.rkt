#lang rosette
#| Checks region induction over open boundary inputs and sealed sibling contracts. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [equal? same-sort?])
         "rtl-boundary.rhm" "proof.rkt" (submod "proof.rkt" cycle-evidence)
         "../rhodium/formal/spec-engine.rkt" "../rhodium/formal/engine.rkt"
         "../rhodium/formal/transaction-induction.rkt"
         (only-in "../rhodium/formal/snapshot.rhm" cut_snapshot)
         (only-in "../rhodium/formal/port-types.rhm" leaf_layout)
         (only-in "../rhodium/formal/refinement.rkt" unpack-pins admit-exchanges!
                  [check-refinement-phase! check!]))
(provide prove-region)

#| Cut all siblings at once. The selected children have checked public steps;
   unrelated outputs are arbitrary, never constraints on the region. |#
(define (open-region top)
  (define definitions (for/hash ([pair (last (describe_definition top))])
                        (values (car pair) (cadr pair))))
  (define plan (prepare_transition_snapshot (cut_snapshot top definitions) "clock"))
  (define inputs (symbolic_transition_inputs plan))
  (define edge (step_transition plan (symbolic_transition_state plan) inputs))
  (check! 'region-wiring #t
          (for/list ([ob (transition_step_obligations edge)])
            (cons (hash-ref ob "label" "rtl-domain") (hash-ref ob "condition"))))
  (values inputs (transition_step_outputs edge)))

#| Use the certified physical layout in both directions, including packed record fields. |#
(define (at-site k layout types wires)
  (define raw
    (unpack-pins layout (for/hash ([name (hash-keys layout)])
                          (values name (hash-ref wires (if (equal? k "") name (format "@~a.~a" k name)))))))
  (for/hash ([(name sort) types])
    (define v (hash-ref raw name))
    (values name (if (same-sort? sort '("bool")) (bveq v (bv 1 1)) v))))

#| Rebind each history and physical wire by its exact name. No synthesized input defaults. |#
(define (evaluate model fields)
  (spec-edge-at model (hash)
                (for/hash ([k (in-hash-keys (hash-ref model "inputs"))])
                  (values k (hash-ref fields k)))))

#| Treat a partially defined predicate as a failure, never as a don't-care. |#
(define (predicates step)
  (cons (cons 'defined (&& (edge-legal step) (edge-defined step)))
        (for/list ([(k o) (edge-outputs step)])
          (cons k (&& (observation-care o) (observation-value o))))))

#| Establish all state lemmas on reset and prove the visible transition from arbitrary related
   histories. Only explicitly external, input-only conditions may remain undischarged. |#
(define (prove-region top bindings proofs external boundaries connections invariants assertions left right)
  (when (or (hash-empty? bindings)
            (and (hash-empty? (hash-ref assertions "outputs")) (hash-empty? (hash-ref left "outputs"))))
    (error 'region "expected children and a safety obligation"))
  (define-values (opened connected) (open-region top))
  (define reset (bveq (hash-ref opened "reset") (bv 1 1)))
  (define cleared (make-hash))
  (define old (make-hash))
  (define next (make-hash))
  (define fields (make-hash))
  (define internal (make-hash))
  (define outside (make-hash))
  (define verdicts (make-hash))
  (define driven (make-hasheq))
  #| Open sites have physical pins but supply no evidence, promises or state. |#
  (define (sample-site k child layout)
    (match-define (list _ ins outs) (clocked_pin_schema child))
    (match-define (list il ol) layout)
    (define ci (at-site k il ins (if (equal? k "") opened connected)))
    (define co (at-site k ol outs (if (equal? k "") connected opened)))
    (for* ([side (list ci co)] [(pin value) side])
      (hash-set! fields (format "pin.~a.~a" k pin) value))
    (values ci co))
  (for ([k boundaries] #:unless (hash-has-key? bindings k))
    (define child (if (equal? k "") top (child_definition top k)))
    (sample-site k child (leaf_layout child (interface_prefixes child))))
  (for ([(k binding) bindings])
    (match-define (list child spec) binding)
    (unless (eq? child (child_definition top k)) (error 'region "wrong occurrence ~a" k))
    (define-values (site requirement) (region-site k child spec (hash-ref proofs k)))
    (define-values (ci co) (sample-site k child (monitor-site-layout site)))
    (for ([wire (symbolics (hash-values co))]) (hash-set! driven wire #t))
    (define-values (legal before _pre after _post seed)
      ((monitor-site-advance site) ci co (hash) (hash)))
    (hash-set! verdicts k legal)
    (for ([(name v) seed]) (hash-set! cleared name v))
    (for ([(name v) before]) (hash-set! old name v))
    (for ([(name v) after])
      (hash-set! next name v)
      (hash-set! fields (string-append "after." (substring name 8)) v))
    (when requirement
      (define-values (step _) (requirement ci co before))
      (hash-set! (if (member k external) outside internal) k (monitor-allowed? step))))

  (check! 'region-connection #t (predicates (evaluate connections fields)))
  (for ([k external])
    (define need (hash-ref outside k))
    (when (ormap (lambda (v) (hash-ref driven v #f)) (symbolics need))
      (error 'region "external premise depends on region output: ~a" k)))
  (for ([(k v) old]) (hash-set! fields k v))
  (define environment (andmap values (hash-values outside)))
  (define before (andmap cdr (predicates (evaluate invariants old))))
  (define initial (&& reset (spec-state-legal? old)))
  (define active (&& (! reset) environment (spec-state-legal? old) before))
  (define post (predicates (evaluate invariants next)))
  (define guaranteed (andmap values (hash-values verdicts)))
  #| Admit each internal requirement without assuming any yet-unproved sibling verdict. |#
  (define (admit phase domain)
    (define independent
      (for/fold ([ok domain]) ([(k v) verdicts] #:unless (hash-has-key? internal k)) (&& ok v)))
    (admit-exchanges! phase independent (hash->list internal) verdicts))
  (check! 'region-reset initial (list (cons 'external environment)))
  (admit 'region-reset-input initial)
  (check! 'region-reset (&& initial guaranteed)
          (append post (for/list ([(k v) cleared])
                         (cons k (equivalent-value? v (hash-ref next k))))))
  (admit 'region-step-input active)
  (define admitted (&& active guaranteed))
  (define checks (evaluate assertions fields))
  (define a (evaluate left fields))
  (define b (evaluate right fields))
  (define comparisons
    (for/list ([(k x) (edge-outputs a)])
      (define y (hash-ref (edge-outputs b) k))
      (cons (successor-part k)
            (&& (observation-care x) (observation-care y)
                (equivalent-value? (observation-value x) (observation-value y))))))
  (check! 'region-step admitted
          (append post (predicates checks)
                  (list (cons 'comparison-domain (&& (edge-defined a) (edge-defined b))))))
  ;; Independent comparisons let the solver compact untouched payload fields
  ;; for each query; a single large conjunction forces unrelated lane choices.
  (for ([goal comparisons])
    (check! 'region-step admitted (list goal)))
  (check-monitor-covers! check! admitted checks)
  (region-result (sort (remove-duplicates
                        (append-map (lambda (k) (proof-conditions (hash-ref proofs k))) external)) string<?)))
