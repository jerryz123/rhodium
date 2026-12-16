#lang racket/base
;; Runs all formal tests in one importing thread so Rosette owns one initialized term cache.
;; SPDX-License-Identifier: Apache-2.0

(require "engine-suite.rkt" "examples-suite.rkt"
         (submod "chi-ram-scheduler.rkt" test))
