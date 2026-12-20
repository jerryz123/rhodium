#lang racket/base
#| Compiles and loads native leaf transitions and marshals explicit-state replay through the FFI. |#
;; SPDX-License-Identifier: Apache-2.0
(require ffi/unsafe ffi/unsafe/custodian racket/file racket/list racket/match racket/path racket/port
         racket/system racket/treelist "spec-cpp.rhm")
(provide native-runner assumption_failure_name prepare-native-runners call-with-replay-cache)

(struct exn:fail:assumption exn:fail (predicate))

#| Return the violated input predicate only for a native assumption failure. |#
(define (assumption_failure_name e)
  (and (exn:fail:assumption? e) (exn:fail:assumption-predicate e)))

(struct field (name type offset) #:transparent)
(struct layout (fields size) #:transparent)
(define cache (make-weak-hasheq))
(define compile-lock (make-semaphore 1))
(define replay-cache (make-parameter #f))

#| Keep equal checked snapshots alive across the scenarios of one regression run.
   Ordinary step_spec callers retain only the weak identity cache. |#
(define (call-with-replay-cache run)
  (parameterize ([replay-cache (make-hash)]) (run)))

#| Assign fixed offsets once, with one presence byte before each optional field. |#
(define (make-layout schema [optional? #f] [start 0])
  (define offset start)
  (define fields
    (for/list ([(name type) (in-hash schema)])
      (define position (+ offset (if optional? 1 0)))
      (set! offset (+ position (field_width type)))
      (field name type position)))
  (layout fields offset))

#| Encode a validated Rhombus value; native integers use host byte order and wide words use little-endian bytes. |#
(define (put! buf at type value)
  (match type
    [(list "bool") (bytes-set! buf at (if value 1 0))]
    [(list "bits" (? (lambda (n) (<= n 64))))
     (integer->integer-bytes value (field_width type) #f (system-big-endian?) buf at)]
    [(list "bits" n)
     (for ([i (in-range (field_width type))])
       (bytes-set! buf (+ at i) (bitwise-bit-field value (* 8 i) (* 8 (add1 i)))))]
    [(list "seq" n t)
     (integer->integer-bytes (treelist-length value) 8 #f (system-big-endian?) buf at)
     (for ([v (in-treelist value)] [i (in-naturals)])
       (put! buf (+ at 8 (* i (field_width t))) t v))]))

#| Decode only the live prefix of sequences, including Boolean and arbitrary-width elements. |#
(define (get buf at type)
  (match type
    [(list "bool") (not (zero? (bytes-ref buf at)))]
    [(list "bits" (? (lambda (n) (<= n 64))))
     (integer-bytes->integer buf #f (system-big-endian?) at (+ at (field_width type)))]
    [(list "bits" n)
     (for/fold ([v 0]) ([i (in-range (sub1 (field_width type)) -1 -1)])
       (+ (arithmetic-shift v 8) (bytes-ref buf (+ at i))))]
    [(list "seq" n t)
     (for/treelist ([i (in-range (integer-bytes->integer buf #f (system-big-endian?) at (+ at 8)))])
       (get buf (+ at 8 (* i (field_width t))) t))]))

#| Pair the C++ entry point and its host adapter so they always use the same layout. |#
(define (prepare-leaf model index)
  (define name (string->immutable-string (format "Replay~a" index)))
  #| Fetch a checked leaf section from its plain-data snapshot. |#
  (define (section k) (hash-ref model k))
  (define predicates (sort (hash-keys (section "assumptions")) string<?))
  (define states (make-layout (section "state")))
  (define inputs (make-layout (section "inputs") #f (layout-size states)))
  #| Allocate a presence flag and payload for each named observation. |#
  (define (view-layout key start)
    (make-layout (for/hash ([(k pair) (in-hash (section key))])
                   (values k (second (second pair)))) #t start))
  (define outputs (view-layout "outputs" (layout-size states)))
  (define events (view-layout "events" (layout-size outputs)))
  #| Translate the explicit-state replay API to the same typed transition used by tick. |#
  (define source
    (with-output-to-string
      (lambda ()
        (display (model_source model name))
        (printf "namespace rspecsim_~a {\n" (cpp_id name))
        (printf "extern \"C\" const char* step~a(int mode,const Byte* in,Byte* out) { try {\n" index)
        (displayln "Model::State old{}; Model::Inputs pins{}; Model::State next{};")
        (for ([fields (list states inputs)] [object '("old" "pins")])
          (for ([f (layout-fields fields)])
            (printf "read_field(in+~a, ~a.~a);\n" (field-offset f) object (cpp_id (field-name f)))))
        #| Marshal an optional field only when the model published a value. |#
        (define (optional f value)
          (printf "if (~a) { out[~a]=1; store(out+~a, *~a); }\n"
                  value (sub1 (field-offset f)) (field-offset f) value))
        (for ([f (layout-fields outputs)] [mode (in-naturals 1)])
          (printf "if (mode == ~a) { auto value = Model::offer_~a(old,pins);\n" mode (cpp_id (field-name f)))
          (optional f "value")
          (displayln "return nullptr; }"))
        (displayln "auto edge = Model::transition(old, pins, next);")
        (for ([f (layout-fields states)])
          (printf "store(out+~a, next.~a);\n" (field-offset f) (cpp_id (field-name f))))
        (for ([fields (list outputs events)] [object '("edge.outputs" "edge.events")])
          (for ([f (layout-fields fields)])
            (optional f (format "~a.~a" object (cpp_id (field-name f))))))
        ;; On failure no fields are returned. Use the first byte to distinguish a
        ;; partial expression from a binding or input-contract error.
        (displayln "return nullptr; } catch(const Undefined& e) { out[0]=1; return e.what(); }")
        (displayln "catch(const Assumption& e) { out[0]=2; store(out+1, e.index); return e.what(); }")
        (displayln "catch(const Error& e) { out[0]=0; return e.what(); } } }"))))
  (define offers (for/hash ([f (layout-fields outputs)] [i (in-naturals 1)])
                   (values (field-name f) (cons i f))))
  #| Buffers belong to this invocation so replay and concurrent calls have independent results. |#
  (define ((bind calls) state sample offer undefined-step)
    (define in (make-bytes (max 1 (layout-size inputs))))
    (define out (make-bytes (max 9 (layout-size events))))
    (for ([fields (list states inputs)] [bindings (list state sample)])
      (for ([f (layout-fields fields)] #:when (hash-has-key? bindings (field-name f)))
        (put! in (field-offset f) (field-type f) (hash-ref bindings (field-name f)))))
    (define selected (and offer (hash-ref offers offer)))
    (define status ((vector-ref calls index) (if selected (car selected) 0) in out))
    ;; The finalizer belongs to the entire library. Keep it live through the foreign call.
    (void/reference-sink calls)
    (when status
      (case (bytes-ref out 0)
        [(1) (undefined-step status)]
        [(2) (define index (integer-bytes->integer out #f (system-big-endian?) 1 9))
             (raise (exn:fail:assumption status (current-continuation-marks) (list-ref predicates index)))]
        [else (error 'rspecsim "~a" status)]))
    #| Test the flag immediately preceding an observation payload. |#
    (define (present? f) (positive? (bytes-ref out (sub1 (field-offset f)))))
    #| Convert a single returned field to its declared host type. |#
    (define (read-field f) (get out (field-offset f) (field-type f)))
    #| Omit inactive observations while preserving false and zero payloads. |#
    (define (read-map fields optional?)
      (for/hashalw ([f (layout-fields fields)] #:when (or (not optional?) (present? f)))
        (values (field-name f) (read-field f))))
    (if selected
        (let ([f (cdr selected)]) (values (present? f) (read-field f)))
        (values (read-map outputs #t) (read-map events #t) (read-map states #f))))
  (values source bind))

#| Load the generated shared library before discarding its private POSIX build directory. |#
(define (load-steps sources)
  (define cxx (or (find-executable-path (or (getenv "CXX") "c++"))
                  (error 'rspecsim "native execution requires a C++17 compiler (set CXX)")))
  (define dir (make-temporary-file "rspecsim~a" 'directory))
  (dynamic-wind
   void
   (lambda ()
     (define cpp (build-path dir "leaf.cpp"))
     (define lib (build-path dir (path-add-extension "leaf" (system-type 'so-suffix))))
     (call-with-output-file cpp
       (lambda (out)
         (display (runtime_source) out)
         (for ([source sources]) (display source out))))
     (unless (system* cxx "-std=c++17" "-O2" "-shared" "-fPIC" cpp "-o" lib)
       (error 'rspecsim "native spec compilation failed"))
     (define owner (make-custodian-at-root))
     (with-handlers ([exn? (lambda (e) (custodian-shutdown-all owner) (raise e))])
       (define library (ffi-lib lib #:global? #f #:custodian owner))
       (define calls
         (for/vector ([i (in-range (length sources))])
           (get-ffi-obj (format "step~a" i) library (_fun _int _bytes _bytes -> _string/utf-8))))
       (register-finalizer calls (lambda (_) (custodian-shutdown-all owner)))
       calls))
   (lambda () (delete-directory/files dir))))

#| Keep only the latest specialization per identity or snapshot. A RAM sweep
   must neither reuse a different word's code nor pin a library for every word. |#
(define (lookup runners key address)
  (define entry (hash-ref runners key #f))
  (and entry (equal? (car entry) address) (cdr entry)))

#| Under the compile lock, group by the complete immutable snapshot before
   emitting C++. Publish only after every entry point has loaded successfully. |#
(define (prepare-locked! models snapshot address)
  (define compiled (or (replay-cache) (make-hash)))
  (define pending
    (for/hasheq ([model models] #:unless (lookup cache model address))
      (values model (snapshot model))))
  (define misses
    (remove-duplicates
     (for/list ([key (in-hash-values pending)] #:unless (lookup compiled key address)) key)))
  (unless (null? misses)
    (define-values (sources adapters)
      (for/lists (sources adapters) ([key misses] [i (in-naturals)])
        (prepare-leaf key i)))
    (define calls (load-steps sources))
    (for ([key misses] [bind adapters])
      (hash-set! compiled key (cons address (bind calls)))))
  (for ([(model key) (in-hash pending)])
    (hash-set! cache model (hash-ref compiled key))))

#| Warm the identity cache for all leaves of one trace without sharing their state. |#
(define (prepare-native-runners models snapshot)
  (call-with-semaphore compile-lock
    (lambda () (prepare-locked! models snapshot (current_watched_address)))))

#| On a miss, acquire the runner before releasing the lock so another thread's
   address change cannot replace the entry between compilation and lookup. |#
(define (native-runner model snapshot)
  (define address (current_watched_address))
  (or (lookup cache model address)
      (call-with-semaphore compile-lock
        (lambda ()
          (prepare-locked! (list model) snapshot address)
          (lookup cache model address)))))
