#lang racket/base
;; Run runner, language and client regressions with one Rosette term cache.
;; SPDX-License-Identifier: Apache-2.0

(require "spec-symbolic-test.rhm"
         (submod "discovery.rkt" test)
         (submod "selection.rkt" test)
         (submod "parallel-monitors.rkt" test)
         (submod "../../flow/tests/formal/completion-system.rkt" test)
         (submod "../../rhodium/std/tests/formal/sync-ram.rkt" test)
         "../../examples/formal/tests/examples-suite.rkt")
