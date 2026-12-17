#lang racket/base
;; SPDX-License-Identifier: Apache-2.0
(require rackunit racket/format racket/runtime-path "../prove.rkt")
(define-runtime-path root "../..")

(define (example stem) (format "examples/formal/~a" stem))
(define (child site stem name) (list "--child" site (example (string-append stem ".rspl")) name))
(module+ test
  (parameterize ([current-directory root])
    (define args '("examples/formal/queue-pair-series.rhdl" "QueuePairSeries"))
    (check-exn #rx"shared child contract requires supplied evidence" (lambda () (prove-arguments args)))
    (check-exn #rx"unknown implementation occurrence"
               (lambda () (prove-arguments (append (child "mistyped" "queue-pair" "QueuePair") args))))
    ;; Even a successful proof on the exact fanout RTL cannot replace the parent's stronger contract.
    (check-exn #rx"exact public contract"
               (lambda () (prove-arguments '("--child" "fanout" "examples/formal/tests/weak-broadcast.rspl" "weak_leaf"
                                             "examples/formal/broadcast-receipt.rhdl" "BroadcastReceipt" "2" "2"))))))
