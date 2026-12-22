#lang rosette
#| Checks reset and step refinement across independent transaction monitors on actual parent RTL wiring. |#
;; SPDX-License-Identifier: Apache-2.0

(require racket/match (only-in racket/base [equal? same-schema?] [eq? same?])
         "spec-engine.rkt" (only-in "wiring.rhm" wrapper_wiring leaf_protocol))
(provide (struct-out monitor-site) (struct-out guarded-site) (struct-out successor-part)
         open-monitor-sites admit-monitor-inputs! check-monitor-refinement! check-monitor-edge! check-monitor-covers! monitor-allowed? monitor-goals equivalent-value?
         hint-edge (rename-out [related? projection-related?]))

;; A private proof strategy supplies these adapters from already checked evidence.
;; Neither a descriptor nor successful use of this low-level checker is reusable evidence.
(struct monitor-site (definition layout visible advance))
(struct guarded-site monitor-site (premises))

#| Open the parent only. An arbitrary physical output at each occurrence is one shared
   net for all its RTL sinks. Return per-site pin pairs, not any child implementation state. |#
(define (open-monitor-sites top layout bool sites check! #:parent-premises [premises (hash)]
                            #:check-links [check-links void] #:edge-reads [reads (hash)])
  #| Reject a same-shaped substitute before interpreting the recorded port layout. |#
  (define (layout-at name definition)
    (define site (hash-ref sites name #f))
    (unless (and site (same? definition (monitor-site-definition site)))
      (error 'transaction-cut "transaction evidence does not match the RTL occurrence: ~a" name))
    (monitor-site-layout site))
  ;; An extra observed output is an arbitrary open net, not a stronger child guarantee.
  (define graph (wrapper_wiring top layout
                  (for/hash ([(k s) sites])
                    (define prefix (format "output.@~a." k))
                    (values k (append (monitor-site-visible s)
                                      (for/list ([p (in-hash-keys reads)] #:when (string-prefix? p prefix))
                                        (string->immutable-string (substring p (string-length prefix))))))) layout-at bool
                  (for/hash ([(k s) sites] #:when (same-schema? (leaf_protocol (monitor-site-definition s)) "combinational"))
                    (values k #t))))
  (define locals (hash-ref graph "children"))
  (define states (for/hash ([(k model) locals]) (values k (symbolic-spec-state model))))
  (define inputs (fresh-fields (hash-ref graph "inputs")))
  (define-values (outputs edges settled) (wired-edge-at graph locals states inputs))
  (define local-ok (for/fold ([ok settled]) ([e (in-hash-values edges)])
                     (&& ok (edge-legal e) (edge-defined e) (spec-state-legal? (edge-next e)))))
  #| Split qualified graph endpoints only after the layout reader has rejected name collisions. |#
  (define (side pins name)
    (for/hash ([(k v) pins]
               #:when (if name (string-prefix? k (string-append name "."))
                          (not (for/or ([s (hash-keys sites)]) (string-prefix? k (string-append s "."))))))
      (values (if name (string->immutable-string (substring k (add1 (string-length name)))) k) v)))
  (define external (side inputs #f))
  (define allowed (andmap values (hash-values (spec-input-assumptions (hash "assumptions" premises) external))))
  (unless (zero? (hash-count premises))
    (define reset (hash-ref external "reset"))
    (check! 'parent-reset (&& allowed reset) '())
    (check! 'parent-active (&& allowed (! reset)) '()))
  (check! 'wrapper-rtl allowed (list (cons 'defined local-ok)))
  (define pins (for/hash ([k (hash-keys sites)]) (values k (list (side outputs k) (side inputs k)))))
  (check-links external pins)
  (admit-monitor-inputs! sites pins external (side outputs #f) allowed check!)
  (values external (side outputs #f) edges pins allowed))

#| Each open child output is a fresh physical net. Follow the actual output symbols in a
   wired premise (including through local logic); only an admitted source can constrain it. |#
(define (admit-monitor-inputs! sites pins inputs outputs allowed check! #:pending [pending (hash)])
  (define owners (make-hasheq))
  ;; Until an exchange has been discharged, its pins are arbitrary. Do not
  ;; allow its verdict to justify a premise needed to discharge that exchange.
  (for ([(k pair) pins] #:unless (hash-has-key? pending k))
    (for ([net (in-hash-values (second pair))]) (hash-set! owners net k)))
  (define status (make-hash))
  (define verdicts (make-hash))
  #| Use only the source's public step, with arbitrary old history and the same physical pins. |#
  (define (source-verdict k)
    (admit! k)
    (hash-ref! verdicts k
      (lambda ()
        (match-define (list ci co) (hash-ref pins k))
        (define-values (legal _old _pre _next _post _init)
          ((monitor-site-advance (hash-ref sites k)) ci co inputs outputs))
        legal)))
  #| Check a site's premises before releasing its verdict; never assume an SCC jointly. |#
  (define (admit! k)
    (case (hash-ref status k #f)
      [(done) (void)]
      [(visiting) (error 'child-input "circular same-edge transaction premise at ~a" k)]
      [else
       (hash-set! status k 'visiting)
       (define site (hash-ref sites k))
       (when (guarded-site? site)
         (define ci (first (hash-ref pins k)))
         (define goals (spec-input-assumptions (hash "assumptions" (guarded-site-premises site)) ci))
         (for ([name (sort (hash-keys goals) string<?)])
           (define goal (hash-ref goals name))
           (define sources (remove-duplicates
                            (for/list ([net (symbolics goal)] #:when (hash-has-key? owners net)) (hash-ref owners net))))
           (define prior (map source-verdict sources))
           (define witness (for*/fold ([w inputs]) ([s sources] [(pin v) (second (hash-ref pins s))])
                             (hash-set w (format "~a.~a" s pin) v)))
           (check! 'child-input (&& allowed (andmap values prior)) (list (cons (format "~a/~a" k name) goal))
                   #:inputs (for/fold ([w witness]) ([(pin v) ci]) (hash-set w (format "~a.~a" k pin) v)))))
       (hash-set! status k 'done)]))
  (for-each admit! (sort (hash-keys sites) string<?)))

#| Legal, defined steps with an affirmative monitor verdict are the only public successors. |#
(define (monitor-allowed? e)
  (define obs (hash-ref (edge-outputs e) "allowed"))
  (&& (edge-legal e) (edge-defined e) (spec-state-legal? (edge-next e))
      (observation-care obs) (observation-value obs)))

#| Each named verdict is a Boolean obligation, not an assumption about sampled pins. |#
(define (monitor-goals step #:before-allowed [obligations '()])
  (define outputs (edge-outputs step))
  (unless (and (hash-has-key? outputs "allowed")
               (andmap (lambda (obs) (boolean? (observation-value obs))) (hash-values outputs)))
    (error 'refinement "expected Boolean monitor verdicts including allowed"))
  (append (for/list ([k (sort (hash-keys outputs) string<?)] #:unless (same-schema? k "allowed"))
            (cons k (holds (hash-ref outputs k))))
          obligations (list (cons 'allowed (monitor-allowed? step)))))

#| Sequence padding is not observable even if different concrete or symbolic slots encode it. |#
(define (equivalent-value? x y)
  (if (sequence-value? x)
      (let ([n (bitvector->natural (sequence-value-count x))])
        (&& (= n (bitvector->natural (sequence-value-count y)))
            (for/fold ([ok #t]) ([a (sequence-value-slots x)] [b (sequence-value-slots y)] [i (in-naturals)])
              (&& ok (=> (< i n) (equal? a b))))))
      (equal? x y)))

#| Bind hints to RTL, public child history, or the supplied occurrence-qualified requirement histories. |#
(define (hint-edge snapshot history regs [inputs #f] [outputs #f] [batch #f] #:required [env #f] #:abstract [abstract #f])
  (define args
    (for/hash ([key (hash-keys (hash-ref snapshot "inputs"))])
      (values key
        (if (hash-has-key? history key) (hash-ref history key)
            (match (regexp-match #px"^([^.]+)[.](.+)$" key)
              [(list _ prefix name)
               (define source (match prefix ["local" regs] ["abstract" abstract] ["required" env] ["input" inputs] ["output" outputs] ["event" batch]))
               (unless (and source (hash-has-key? source name))
                 (error 'refinement "unknown or unavailable hint source: ~a" key))
               (hash-ref source name)])))))
  (spec-edge-at snapshot (hash) args))

#| A predicate is an obligation only if its value is defined and observed. |#
(define (holds obs) (&& (observation-care obs) (observation-value obs)))

;; Keep the public successor failure label while identifying the particular conjunct.
(struct successor-part (description))

#| Keep projection validity, each auxiliary invariant and each cared field independent.
   No part of the successor relation may be assumed while proving another. |#
(define (relation-goals projection domain state)
  (cons (cons (successor-part "projection domain") (&& domain (edge-legal projection) (edge-defined projection)))
        (append
         (for/list ([(key obs) (edge-events projection)])
           (cons (successor-part (format "invariant ~a" key)) (holds obs)))
         (for/list ([(key obs) (edge-outputs projection)])
           (cons (successor-part (format "field ~a" key))
                 (=> (observation-care obs) (equivalent-value? (observation-value obs) (hash-ref state key))))))))

#| Premises and initialization require the conjunction of the same projection checks. |#
(define (related? projection domain state)
  (andmap cdr (relation-goals projection domain state)))

#| Check the projection against the public monitor for every legal combination of child steps.
   Each advance allocates independent abstract state, even when two sites use the same evidence. |#
(define (check-monitor-refinement! check! top layout bool sites monitor sample relation checks
                                   #:parent-premises [premises (hash)] #:check-links [check-links void])
  (define-values (inputs outputs locals pin-pairs allowed)
    (open-monitor-sites top layout bool sites check! #:parent-premises premises
                        #:check-links check-links #:edge-reads (hash-ref checks "inputs")))
  #| Child histories must be disjoint; neither declaration order nor equal field names can alias them. |#
  (define (join a b)
    (for/fold ([h a]) ([(k v) b])
      (when (hash-has-key? h k) (error 'transaction-cut "duplicate history: ~a" k))
      (hash-set h k v)))
  (define-values (domain before ok after next-ok child-initial)
    (for/fold ([domain allowed] [before (hash)] [ok #t] [after (hash)] [next-ok #t] [init (hash)])
              ([(name site) sites])
      (match-define (list ci co) (hash-ref pin-pairs name))
      (define-values (legal old pre-ok next post-ok start)
        ((monitor-site-advance site) ci co inputs outputs))
      (values (&& domain legal) (join before old) (&& ok pre-ok) (join after next)
              (&& next-ok post-ok) (join init start))))
  (define local (hash-ref locals "@local" #f))
  (define local-old (if local (edge-state local) (hash)))
  (define local-next (if local (edge-next local) (hash)))
  (define reset (hash-ref inputs "reset"))
  (define-values (batch sampler-ok) (sample inputs outputs))
  (define pre (hint-edge relation before local-old))
  (define post (hint-edge relation after local-next))
  ;; Only private edge obligations get this namespace. The public sampler above still sees the parent pins.
  (define edge-outputs
    (for*/fold ([all outputs]) ([(site pair) pin-pairs] [direction pair] [(pin net) direction])
      (define path (format "@~a.~a" site pin))
      (when (hash-has-key? all path) (error 'refinement "ambiguous child pin: ~a" path))
      (hash-set all path net)))
  (define side (hint-edge checks before local-old inputs edge-outputs batch))
  (check-monitor-edge! check! monitor batch reset domain pre post
                       (hint-edge relation child-initial local-next)
                       (list (cons 'sampler sampler-ok)) #:pre-ok ok #:post-ok next-ok #:side side))

#| Ask for a feasible active sample separately; no cover can restrict a safety check. |#
(define (check-monitor-covers! check! domain step)
  (for ([(k v) (edge-events step)]) (check! (format "cover/~a" k) (&& domain (holds v)) '())))

#| Start reset from arbitrary legal, independent histories. Only active edges may assume the
   old relation and input verdict; the post-edge relation is a conclusion in both phases. |#
(define (check-monitor-edge! check! monitor batch reset domain pre post initial-projection obligations
                             #:pre-ok [ok #t] #:post-ok [next-ok #t] #:side [side #f]
                             #:require-edge [env #f] #:require-initial [env-initial #f]
                             #:old [old (symbolic-spec-state monitor)] #:step [step (spec-edge-at monitor old batch)]
                             #:reset-projection [reset-projection post] #:abstract-fields [fields '()])
  (define admitted (if env (monitor-allowed? env) #t))
  (define legal (&& domain (spec-state-legal? old) (if env (spec-state-legal? (edge-state env)) #t)))
  (define base (&& reset legal))
  (define active (&& (! reset) legal admitted (related? pre ok old)))
  (define goals
    (monitor-goals step #:before-allowed
      (append (if side (append (for/list ([(k v) (edge-outputs side)]) (cons k (holds v)))
                               (list (cons 'checks-defined (edge-defined side)))) '())
              obligations)))
  (define successor (relation-goals post next-ok (edge-next step)))
  (define initial (spec-initial-state monitor))
  (check! 'reset base
    (append (for/list ([k fields])
              (cons (string-append "reset-history:" k)
                    (equivalent-value? (hash-ref (edge-next step) k) (hash-ref initial k))))
            (if env
                (list (cons 'reset-admitted admitted)
                      (cons 'history-reset (for/fold ([ok #t]) ([(k v) env-initial])
                                             (&& ok (equivalent-value? v (hash-ref (edge-next env) k)))))) '())
            (list (cons 'initial (related? reset-projection next-ok initial))
                  (cons 'declared-initial (related? initial-projection #t initial)))
            goals (list (cons 'successor (andmap cdr successor)))))
  (check! 'step active (append goals successor))
  (check-monitor-covers! check! active step)
  (when side (for ([(k v) (edge-events side)]) (check! k (&& active (holds v)) '())))
  (void))
