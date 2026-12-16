#lang rosette
;; SPDX-License-Identifier: Apache-2.0
(require rackunit racket/match
         (only-in "../../../rspecl/rtl-boundary.rhm" interface_prefixes)
         (only-in "../port-types.rhm" leaf_layout)
         (only-in "../snapshot.rhm" formal_snapshot)
         (only-in "../refinement.rkt" pack-pins)
         "../engine.rkt" "record-pins.rkt" "sync-ram-fixture.rhm")

(module+ test
  (test-case "non-power-of-two depth and non-byte granules"
    (define top (lane_ram 3 5 3))
    (define plan (prepare_transition_snapshot (formal_snapshot top) "clock"))
    (match-define (list inputs _) (leaf_layout top (interface_prefixes top)))
    (define request (packet-type top "port" "inputs" "request"))
    (define regs (transition_registers plan))
    (define (key suffix)
      (hash-ref (findf (lambda (r) (string-suffix? (hash-ref r "name") suffix)) regs) "name"))
    (define cell (key "storage[1]"))
    (define read-q (key "storage.read_write.read_data"))
    (define state (for/hash ([r regs]) (define k (hash-ref r "name")) (values k (if (equal? k cell) #x7fff 0))))
    (define (step rst valid wr addr mask)
      (define rq (pack request (hash "valid" valid "bits" (hash "address" addr "write" wr "mask" mask))))
      (transition_step_state (step_transition plan state (pack-pins inputs (hash "reset" rst "port.request" rq)))))
    (define idle (step #t 0 0 1 0))
    (check-equal? (hash-ref idle cell) (bv #x7fff 15))
    (check-equal? (hash-ref (step #f 1 0 1 0) read-q) (bv #x7fff 15))
    (define masked (step #f 1 1 1 5))
    (check-equal? (hash-ref masked cell) (bv #x3e0 15))
    (for ([s (list idle masked (step #f 1 0 3 0))])
      (for ([v '(0 32767)])
        (check-true (sat? (solve (assert (bveq (hash-ref s read-q) (bv v 15))))))))))
