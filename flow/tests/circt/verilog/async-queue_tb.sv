// SPDX-License-Identifier: Apache-2.0
module async_queue_tb;
  bit enqueue_clock, enqueue_reset, dequeue_clock, dequeue_reset;
  bit push, pop;
  logic ready, valid;
  logic [7:0] data, result;
  AsyncQueueExample dut(.*);

  logic [7:0] expected[$];
  int accepted, delivered;
  bit stalled;
  logic [7:0] held;

  task automatic tick(input bit writer, reader);
    #1;
    if (enqueue_reset && dequeue_reset) begin
      assert (!ready && !valid);
      expected.delete();
      stalled = 0;
    end else begin
      if (stalled) assert (valid && result == held);
      if (valid) begin
        assert (expected.size() > 0);
        assert (result == expected[0]);
      end
      if (ready) assert (expected.size() < 4);
      stalled = valid && !(reader && pop);
      held = result;
      if (reader && valid && pop) begin
        void'(expected.pop_front());
        delivered++;
      end
      if (writer && push && ready) begin
        expected.push_back(data);
        accepted++;
      end
    end
    enqueue_clock = writer;
    dequeue_clock = reader;
    #1;
    enqueue_clock = 0;
    dequeue_clock = 0;
    #1;
  endtask

  task automatic flush;
    enqueue_reset = 1;
    dequeue_reset = 1;
    tick(1, 0);
    tick(0, 1);
    tick(1, 1);
    enqueue_reset = 0;
    dequeue_reset = 0;
    #1;
    assert (ready && !valid);
  endtask

  initial begin
    push = 1;
    pop = 0;
    flush();
    for (int i = 0; i < 4; i++) begin
      data = 8'(i);
      tick(1, 0);
    end
    assert (!ready && accepted == 4);
    repeat (6) tick(1, 0);
    repeat (2) tick(0, 1);
    assert (!valid);
    tick(0, 1);
    assert (valid && result == 0);
    repeat (8) tick(1, 1);
    assert (!ready && accepted == 4);
    pop = 1;
    tick(0, 1);
    assert (valid && result == 1);
    tick(1, 0);
    assert (!ready);
    tick(1, 0);
    assert (ready);
    repeat (3) tick(0, 1);
    assert (!valid && delivered == 4);

    pop = 0;
    repeat (10) tick(1, 1);
    assert (valid && !ready);
    flush();
    accepted = 0;
    delivered = 0;
    for (int i = 0; i < 5000; i++) begin
      push = $urandom_range(3) != 0;
      pop = $urandom_range(2) != 0;
      data = 8'(accepted);
      if (i < 2500) tick(i % 2 == 0, i % 5 == 0);
      else tick(i % 7 == 0, i % 3 == 0);
    end
    push = 0;
    pop = 1;
    repeat (12) tick(1, 1);
    assert (expected.size() == 0 && accepted == delivered && delivered > 300);
    assert (ready && !valid);
    $display("AsyncQueue passed: %0d transfers after reset", delivered);
    $finish;
  end
endmodule
