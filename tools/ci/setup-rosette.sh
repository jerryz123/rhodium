#!/usr/bin/env bash
# Install the solver toolchain only in the dedicated formal dependency cache.
# SPDX-License-Identifier: Apache-2.0
set -euo pipefail

case "${1:?install or verify}" in
  install)
    # Full Racket supplies the remaining libraries. Never resolve these three at HEAD.
    for pin in custom-load:142b32a0381d271f4bc6efbbcf3d306a0ee55566 \
               rfc6455:e3a87e914e25841a6e1bb996aa001aeb178284bf \
               rosette:373c8c35e4a7667f38fce10cf0b74ae17de07f1d; do
      raco pkg install --user --batch --no-docs --deps fail --checksum "${pin#*:}" "${pin%%:*}"
    done
    ;;
  verify)
    tools/run-racket.sh -e '
      (require rosette racket/system pkg/lib)
      (define binary (build-path (pkg-directory "rosette") "bin" "z3"))
      (unless (and (file-exists? binary)
                   (regexp-match? #rx"^Z3 version 4[.]8[.]8 "
                     (with-output-to-string (lambda () (system* binary "-version")))))
        (error (quote formal) "expected Rosette Z3 4.8.8"))
      (define-symbolic x integer?)
      (unless (and (sat? (solve (assert (= x 7))))
                   (unsat? (solve (assert (= (* 2 x) 7)))))
        (error (quote formal) "solver probe failed"))'
    ;;
  *) exit 2 ;;
esac
