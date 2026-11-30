#lang rosette
;; SPDX-License-Identifier: Apache-2.0
(require rackunit racket/match "../../../rspecl/runner.rkt" "../../../rspecl/proof.rkt"
         (only-in "../../../rspecl/rtl-boundary.rhm" clocked_pin_schema)
         (only-in "../../../examples/formal/chi-ram-scheduler.rspl" CHIRamOperationScheduler)
         (only-in "../../../examples/formal/completion-system.rspl" CompletionQueue)
         "scheduler-binding.rhm" "exchange-replay.rkt")

(define (row #:reset [rst #f] #:read [r #f] #:write [w #f] #:return [ret #f]
             #:read-ready [rr #f] #:write-ready [wr #f])
  (hash "reset" rst "read_request.valid" (not (false? r)) "read_request.bits" (or r 0)
        "write_request.valid" (not (false? w)) "write_request.bits" (or w 0)
        "completion.valid" (not (false? ret)) "completion.bits" (or ret 0)
        "read_response.ready" rr "write_response.ready" wr))

(define (retirements trace lane)
  (define prefix (string-append lane "_response."))
  (for/list ([edge trace] #:when
             (and (hash-ref (first edge) (string-append prefix "ready"))
                  (hash-ref (first edge) (string-append prefix "valid"))))
    (hash-ref (first edge) (string-append prefix "bits"))))
(module+ test
  (for ([shape '((1 3) (3 1) (2 2))])
    (test-case (format "independent conditional cuts and replay: ~a" shape)
      (match-define (list top mutant) (apply pair shape))
      (define seals (for/hash ([site '("read_completions" "write_completions")])
                      (values site (prove-design (child_definition top site) CompletionQueue))))
      (define view (CHIRamOperationScheduler top #:transaction_view #t))
      (define req (exchange CHIRamOperationScheduler top))
      (define proof (prove-design top CHIRamOperationScheduler #:children seals))
      ;; The environment owes correctly tagged requests and a prior same-lane issue per return.
      (check-exn #rx"requires discharge" (lambda () (transaction-step proof view (hash) (hash))))
      (check-exn #rx"missing temporal supplier" (lambda () (prove-transaction top view seals)))
      (check-exn #rx"child-premise-step/.*completions not proved"
                 (lambda () (prove-transaction mutant view seals #:requires (list "exchange" req))))
      (match-define (list _ inputs _) (clocked_pin_schema top))
      (define op-width (second (hash-ref inputs "write_request.bits")))
      (define data-width (- (second (hash-ref inputs "completion.bits")) op-width))
      (define (result op data) (+ (arithmetic-shift op data-width) data))
      (define wr (+ (arithmetic-shift 1 (sub1 op-width)) 19))
      (define rd 37)
      (define w-result (result wr (+ (arithmetic-shift 1 (sub1 data-width)) 23)))
      (define r-result (result rd 17))
      ;; Reach each concrete bound together, then drain the lanes independently.
      ;; Distinct low and high payload bits make a reordered or narrowed return observable.
      (match-define (list r-depth w-depth) shape)
      (define issued (append (for/list ([i (in-range r-depth)]) (+ rd i))
                             (for/list ([i (in-range w-depth)]) (+ wr i))))
      (define returned (for/list ([op issued] [i (in-naturals)])
                         (result op (+ (arithmetic-shift 1 (sub1 data-width)) i))))
      (define full (rtl-trace top
                     (append (list (row #:reset #t))
                       (for/list ([op issued] [prev (cons #f returned)])
                         (if (< op wr) (row #:read op #:return prev) (row #:write op #:return prev)))
                       (list (row #:read rd #:write wr #:return (last returned)))
                       (make-list w-depth (row #:write-ready #t))
                       (make-list r-depth (row #:read-ready #t)))))
      (for ([edge full] [v (verdicts view full)] [p (verdicts req full)])
        (check-equal? (second edge) '())
        (check-true (hash-ref v "allowed"))
        (check-true (hash-ref p "allowed")))
      (define blocked (first (list-ref full (add1 (length issued)))))
      (check-false (hash-ref blocked "read_request.ready"))
      (check-false (hash-ref blocked "write_request.ready"))
      (for ([lane '("read" "write")] [expected (list (take returned r-depth) (drop returned r-depth))])
        (check-equal? (retirements full lane) expected))
      ;; The previous write returns as a new read wins. Neither output is ready;
      ;; later drain just the read, hold the write, then retire the full write record.
      (define rows (list (row #:reset #t) (row #:write wr) (row #:read rd #:return w-result)
                         (row #:return r-result) (row #:read-ready #t) (row) (row #:write-ready #t)))
      (define good (rtl-trace top rows))
      (define bad (rtl-trace mutant rows))
      (for ([r good] [v (verdicts view good)] [p (verdicts req good)])
        (check-equal? (second r) '()) (check-true (hash-ref v "allowed")) (check-true (hash-ref p "allowed")))
      (check-true (andmap (lambda (r) (hash-ref r "allowed")) (verdicts req bad)))
      (check-true (hash-ref (first (list-ref good 3)) "write_response.valid"))
      (check-equal? (hash-ref (first (list-ref good 4)) "read_response.bits") r-result)
      (check-equal? (hash-ref (first (last good)) "write_response.bits") w-result)
      (define crossed (first (list-ref bad 3)))
      (check-true (hash-ref crossed "read_response.valid"))
      (check-false (hash-ref crossed "write_response.valid"))
      (check-equal? (hash-ref crossed "read_response.bits") w-result)
      (check-false (hash-ref (list-ref (verdicts view bad) 3) "write-oldest"))
      ;; With no current request the mutant spends a nonexistent read credit;
      ;; a positive aggregate balance would fail to catch this at the return edge.
      (define idle (list (row #:reset #t) (row #:write wr) (row #:return w-result) (row)))
      (check-not-false (member "completion_queue_completion_has_request"
                               (second (list-ref (rtl-trace mutant idle) 2))))
      ;; When both lanes have credit, no child assertion detects the crossed return.
      ;; The public ordering/payload monitor still rejects it without looking at child state.
      (define both (rtl-trace mutant (list (row #:reset #t) (row #:write wr) (row #:read rd)
                                           (row #:return w-result) (row))))
      (check-true (andmap (lambda (edge) (null? (second edge))) both))
      (check-true (andmap (lambda (v) (hash-ref v "allowed")) (verdicts req both)))
      (check-false (hash-ref (last (verdicts view both)) "read-oldest"))
      (define mislabeled (rtl-trace top (list (row #:reset #t) (row #:write wr)
                                               (row #:return (result rd 23)))))
      (check-false (hash-ref (last (verdicts req mislabeled)) "read-return-credit"))
      ;; Fill both reservation budgets before any returns. Return the writes first, in
      ;; reverse order, then reads; the scheduler preserves arrival order, not issue order.
      (define reverse-returns (reverse returned))
      (define delayed (rtl-trace top
        (append (list (row #:reset #t))
                (for/list ([op issued]) (if (< op wr) (row #:read op) (row #:write op)))
                (list (row) (row))
                (for/list ([packet reverse-returns]) (row #:return packet))
                (make-list (max r-depth w-depth) (row #:read-ready #t #:write-ready #t)))))
      (for ([edge delayed] [v (verdicts view delayed)] [p (verdicts req delayed)])
        (check-equal? (second edge) '()) (check-true (hash-ref v "allowed")) (check-true (hash-ref p "allowed")))
      (for ([lane '("read" "write")] [expected (list (reverse (take returned r-depth)) (reverse (drop returned r-depth)))])
        (check-equal? (retirements delayed lane) expected)))))
