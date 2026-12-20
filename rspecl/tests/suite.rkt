#lang racket/base
;; Run language and generic proof API regressions with one Rosette term cache.
;; SPDX-License-Identifier: Apache-2.0

(require "spec-symbolic-test.rhm"
         (submod "../trace-proof.rkt" test)
         (submod "discovery.rkt" test)
         (submod "parallel-monitors.rkt" test))
