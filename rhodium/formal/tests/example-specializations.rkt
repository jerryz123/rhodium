#lang racket/base
;; SPDX-License-Identifier: Apache-2.0
(require rackunit racket/format racket/runtime-path "../../../rspecl/prove.rkt")
(define-runtime-path root "../../..")

(define (example stem) (format "examples/formal/~a" stem))
(define (child site stem name) (list "--child" site (example (string-append stem ".rspl")) name))
(define (run stem name args #:flow? [flow? #f] #:view [view #f] #:children [choices '()])
  (define argv
    (append (if flow? (list "--spec" (example (string-append stem ".rspl"))) '())
            (if view (list "--view" view) '()) choices
            (list (string-append (if flow? "flow/" "examples/formal/") stem ".rhdl") name)
            (map ~a args)))
  (test-case (~a argv)
    (parameterize ([current-directory root]) (prove-arguments argv))))

(module+ test
  ;; The three policy matrices live with their ordinal observers, not here:
  ;; arbiter-queue-transactions, arbitrated-broadcast, and distribution-receipt.
  (for ([n '(1 2 3)] [w '(1 2 8)])
    (for ([stem '("arbiter" "atomic-fork" "broadcast")] [name '("Arbiter" "AtomicFork" "Broadcast")])
      (run stem name (list (format "Bits:~a" w) n) #:flow? #t
           #:view (and (equal? name "Arbiter") "arbitrated_transfers")))
    (run "queued-fork" "QueuedFork" (list n w))
    (for ([queued '("true" "false")])
      (run "broadcast-receipt" "BroadcastReceipt" (list n w (string-append "queued=" queued))
           #:children (if (equal? queued "true") (child "fanout" "queued-fork" "QueuedFork")
                          (child "fanout" "broadcast" "Broadcast")))))
  (for ([w '(1 2 8)])
    (for ([view '("ArbitratedCapture" "arbitrated_capture_zero" "arbitrated_capture_from_bit")])
      (run "gated-capture" "ArbitratedCapture" (list w) #:view view))
    (run "two-tag-rob" "TwoTagROB" (list w))
    (run "logged-two-tag-rob" "LoggedTwoTagROB" (list w))
    (run "stalled-offer" "BufferedStallConsumer" (list w))
    (run "offer-register" "OfferRegister" (list (format "Bits:~a" w)) #:flow? #t)
    (run "offer-queue" "OfferQueue" (list w)))
  (for ([shape '((1 2 2) (2 2 2) (3 2 2) (1 1 1) (2 3 8))])
    (define args (list (caddr shape) (format "depth=~a" (car shape)) (format "lanes=~a" (cadr shape))))
    (run "buffered-arbiter-queue" "BufferedArbiterQueue" args)
    (run "gated-arbiter-queue" "GatedArbiterQueue" args))
  (for* ([d '(1 2 3)] [pipe '("false" "true")])
    (run "completion-system" "CompletionSystem" (list 2 pipe (format "depth=~a" d) "response_width=3")))
  (run "granted-selector" "RegisteredLaneSelector" '())
  (run "gated-capture" "GatedCapture" '())
  (run "gated-capture" "GatedCapture" '() #:view "zero_gate")
  (run "queue-pair" "QueuePair" '(2))
  (for ([shape '((1 1 1) (1 2 2) (2 1 8))])
    (run "queue-pair-series" "QueuePairSeries" shape
         #:children (append (child "front" "queue-pair" "QueuePair") (child "back" "queue-pair" "QueuePair"))))
  ;; Shared cuts nested below concrete cuts must be selectable without a design-specific driver.
  (run "distribution-receipt" "DistributionReceipt" '(2 2 2 2 "round_robin=true" "queued=true")
       #:children (append (child "distribution" "arbitrated-broadcast" "ArbitratedBroadcast")
                          (child "distribution/fanout" "queued-fork" "QueuedFork")
                          (list "--child" "distribution/queue/arbiter_stage" "flow/rr-arbiter.rspl" "RRArbiter")))
  (parameterize ([current-directory root])
    (define args '("examples/formal/queue-pair-series.rhdl" "QueuePairSeries"))
    (check-exn #rx"shared child contract requires supplied evidence" (lambda () (prove-arguments args)))
    (check-exn #rx"unknown implementation occurrence"
               (lambda () (prove-arguments (append (child "mistyped" "queue-pair" "QueuePair") args))))
    ;; Even a successful proof on the exact fanout RTL cannot replace the parent's stronger contract.
    (check-exn #rx"exact public contract"
               (lambda () (prove-arguments '("--child" "fanout" "rhodium/formal/tests/weak-broadcast.rspl" "weak_leaf"
                                             "examples/formal/broadcast-receipt.rhdl" "BroadcastReceipt" "2" "2"))))))
