#lang racket/base
;; SPDX-License-Identifier: Apache-2.0
(require (submod "discovery.rkt" test)
         (submod "example-specializations.rkt" test)
         (submod "arbiter-refinement.rkt" test)
         (submod "atomic-fork.rkt" test)
         (submod "broadcast.rkt" test)
         (submod "broadcast-receipt.rkt" test)
         (submod "arbitrated-broadcast.rkt" test)
         (submod "distribution-receipt.rkt" test)
         (submod "completion-system.rkt" test)
         (submod "sync-ram.rkt" test)
         "selector-refinement.rkt"
         "stalled-offer.rkt"
         (submod "offer-register.rkt" test)
         (submod "offer-queue.rkt" test)
         "arbiter-queue-order.rkt"
         (submod "arbiter-queue-transactions.rkt" test)
         "buffered-arbiter-queue-order.rkt"
         (submod "buffered-arbiter-queue-transactions.rkt" test)
         "gated-arbiter-queue-order.rkt"
         (submod "gated-arbiter-queue-transactions.rkt" test)
         "two-tag-rob-proof.rkt"
         (submod "two-tag-rob-transactions.rkt" test)
         (submod "rob-commit-log.rkt" test)
         (submod "logged-two-tag-rob.rkt" test)
         (submod "logged-refinement.rkt" test)
         (submod "logged-ordinal.rkt" test)
         (submod "two-tag-rob-monitor.rkt" test)
         (submod "two-tag-rob-oracle.rkt" test)
         (submod "shift-queue-replay.rkt" test)
         (submod "shift-queue-induction.rkt" test)
         (submod "queue-pair-transaction-order.rkt" test)
         (submod "shift-queue-transactions.rkt" test)
         (submod "queue-pair-grouped.rkt" test)
         (submod "queue-pair-refinement.rkt" test)
         (submod "parallel-monitors.rkt" test)
         (submod "queue-pair-series.rkt" test)
         "fifo-monitor-equivalence.rkt")
