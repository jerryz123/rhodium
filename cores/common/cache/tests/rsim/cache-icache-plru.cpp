// SPDX-License-Identifier: Apache-2.0
#include "icache.hpp"

int main() {
  return run_test([] {
    initialize_cache();
    check_plru(true);
  });
}
