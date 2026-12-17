#lang rosette
;; SPDX-License-Identifier: Apache-2.0
(require rackunit (only-in "../../../rspecl/tests/exchange-replay.rkt" checked-stepper monitor-log rtl-trace verdicts)
         racket/match
         "../../../rspecl/proof.rkt"
         (only-in "../../../rspecl/runner.rkt" prove-design)
         (prefix-in alternative: "offer-negatives.rspl")
         "offer-mutants.rhdl"
         "../../../rspecl/tests/stall-replay.rhm"
         "../stalled-offer.rspl"
         "composition-checks.rkt"
         (only-in "offer-negatives.rspl" dut [OfferRegister StableClaim])
         (only-in "../offer-queue.rspl" OfferQueue))

(define receipt (StallConsumer stall_sink #:transaction_view #t))
(define required_offer (list-ref (StallConsumer stall_sink #:proof_plan #t) 3))
(test-case "FIFO order does not discharge stability; a bad private invariant fails induction"
  (check-exn #rx"unconditional matching temporal supplier for sink"
             (lambda () (prove-design stall_parent alternative:BufferedStallConsumer)))
  (check-exn #rx"step/successor not proved"
             (lambda () (prove-transaction stall_sink (alternative:StallConsumer #:transaction_view #t)
                                           (hash) #:requires required_offer))))

(test-case "compare the offer on every edge, not only on transfer"
  (check-exn #rx"forward-requirement/offer[.]data not proved"
             (lambda () (prove-design transfer_only_wrapper (mutant-plan StallConsumerWrapper stall_wrapper))))
  (check-exn #rx"history-link/offer[.]data not proved"
             (lambda () (prove-design changing_offer (mutant-plan BufferedStallConsumer stall_parent)))))

(define (pins rst valid ready data) (hash "reset" rst "valid" valid "ready" ready "word" data))
(test-case "the next sample can continue the stall, handshake, or cancel on reset"
  (define-values (pending _) (replay_sample required_offer #f (pins #f #t #f 1)))
  (for ([ready '(#t #f)])
    (define-values (_ok unchanged) (replay_sample required_offer pending (pins #f #t ready 1)))
    (check-true (hash-ref unchanged "allowed"))
    (define-values (_bad changed) (replay_sample required_offer pending (pins #f #t ready 2)))
    (check-false (hash-ref changed "stable-payload"))
    (define-values (_idle withdrawn) (replay_sample required_offer pending (pins #f #f ready 1)))
    (check-false (hash-ref withdrawn "stable-valid")))
  (define-values (cleared reset-ok) (replay_sample required_offer pending (pins #t #f #f 3)))
  (check-true (hash-ref reset-ok "allowed"))
  (check-false (hash-ref cleared "pending"))
  (define-values (_next fresh) (replay_sample required_offer cleared (pins #f #t #t 3)))
  (check-true (hash-ref fresh "allowed")))

(test-case "a transfer-only wrapper remembers zero during a stall"
  (define rows (for/list ([rst '(#t #f #f #f)] [ready '(#f #f #f #t)])
                 (hash "reset" rst "valid" (not rst) "ready" ready "payload" 2)))
  (for ([top (list stall_wrapper transfer_only_wrapper)] [word '(2 0)])
    (check-equal? (hash-ref (last (map (checked-stepper top) rows)) "remembered") word)))

;; Run the public RSPECL monitors over the pinned observations of the complete hierarchy.
(define (replay top trace)
  (define step (checked-stepper top))
  (for/fold ([old #f] [rec #f] [rows '()] #:result (reverse rows)) ([s trace])
    (match-define (list rst push ready data) s)
    (define outputs (step (hash "reset" (= rst 1) "offer" (= push 1) "consume" (= ready 1) "data" data)))
    (define (out name) (hash-ref outputs name))
    (define p (pins (= rst 1) (out "valid") (= ready 1) (out "word")))
    (define-values (next verdict) (replay_sample required_offer old p))
    (define-values (next-rec receipt-verdict) (replay_sample receipt rec (hash-set p "remembered" (out "remembered"))))
    (values next next-rec
            (cons (list (hash-ref verdict "allowed") (hash-ref receipt-verdict "allowed") (out "word") (out "remembered")) rows))))

(test-case "changing live input during a stall breaks the offer before the recorder's handshake"
  (define trace '((1 0 0 0) (0 1 0 1) (0 0 0 2) (0 0 0 3) (0 0 1 3)))
  (define good (replay stall_parent trace))
  (define bad (replay changing_offer trace))
  (check-equal? (map first good) '(#t #t #t #t #t))
  (check-equal? (last good) '(#t #t 1 1))
  (check-equal? (map first bad) '(#t #t #t #f #f))
  (check-equal? (map third (drop bad 2)) '(2 3 1))
  (check-equal? (last bad) '(#f #f 1 2))
  (define cancelled (replay stall_parent '((1 0 0 0) (0 1 0 1) (0 0 0 1) (1 0 0 2) (0 1 0 3) (0 0 1 3))))
  (check-true (andmap (lambda (row) (and (first row) (second row))) cancelled))
  (check-equal? (third (last cancelled)) 3))


(test-case "a stalled OfferRegister may replace its output"
  (check-exn #rx"adjacent-pair/.*not proved" (lambda () (prove-design dut StableClaim)))
  (define claim (StableClaim dut #:transaction_view #t))
  (define rows (for/list ([rst '(#t #f #f #f)] [word '(0 1 2 0)])
                 (hash "reset" rst "update.valid" (not rst) "update.bits" word "egress.ready" #f)))
  (define trace (rtl-trace dut rows))
  (for ([row trace]) (check-equal? (second row) '()))
  (check-equal? (for/list ([edge (drop trace 2)]) (hash-ref (first edge) "egress.bits")) '(1 2))
  (check-equal? (map (lambda (v) (hash-ref v "stable-payload")) (verdicts claim trace)) '(#t #t #t #f)))

(module+ test
  (define queue-view (OfferQueue good_top #:transaction_view #t))
  (test-case "bypassing the pending offer breaks the committed history on handoff"
    ;; Apply the same nominal declaration to the alternate top, resolving its own occurrences.
    (check-exn #rx"step/successor not proved"
               (lambda () (prove-design bypass_top (mutant-plan OfferQueue good_top)))))

  ;; Replay the uncut RTL, then feed only its parent pins to the executable public monitor.
  (define (queue-replay top rows)
    (define trace
      (monitor-log top queue-view
        (for/list ([row rows])
          (match-define (list rst put incoming drain) row)
          (hash "reset" rst "update.valid" put "update.bits" incoming "egress.ready" drain))))
    (list (for/list ([r trace] #:when (hash-has-key? (first r) "retire")) (hash-ref (first r) "retire"))
          (findf pair? (map second trace))))

  (test-case "RTL and rspecsim distinguish committed words from stalled replacements"
    (define prefix '((#t #f 0 #f) (#f #t 1 #f) (#f #t 2 #f)))
    (define drain '((#f #f 2 #t) (#f #f 2 #t) (#f #f 2 #t)))
    (check-equal? (queue-replay good_top (append prefix drain)) '((1 2) #f))
    (check-equal? (queue-replay good_top (append prefix '((#f #t 3 #f)) drain)) '((1 3) #f))
    (check-equal? (queue-replay bypass_top (append prefix drain)) '((2 2) ("retire-committed-head")))))
