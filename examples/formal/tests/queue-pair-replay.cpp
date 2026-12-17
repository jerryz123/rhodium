// SPDX-License-Identifier: Apache-2.0
#include "ports.hpp"
#include <iostream>

int main() {
  int reset, offer, data, consume, ready, valid, head;
  unsigned edges = 0;
  while (std::cin >> reset >> offer >> data >> consume >> ready >> valid >> head) {
    ports::reset = reset;
    ports::ingress_in.pvalid = offer;
    ports::ingress_in.pbits = data;
    ports::egress_in.pready = consume;
    dut.eval();
    // Compare pre-edge pins. -1 denotes an uncared rspecsim observation.
    if ((ready >= 0 && ports::ingress_out.pready != ready) || (valid >= 0 && ports::egress_out.pvalid != valid) ||
        (head >= 0 && ports::egress_out.pbits != head)) {
      std::cerr << "QueuePair edge " << edges << " ready/valid/head: expected "
                << ready << '/' << valid << '/' << head << ", saw "
                << +ports::ingress_out.pready << '/' << +ports::egress_out.pvalid << '/' << +ports::egress_out.pbits << '\n';
      return 1;
    }
    dut.tick();
    ++edges;
  }
  return std::cin.eof() && edges == 8 ? 0 : 1;
}
