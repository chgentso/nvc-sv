// Verify 'disable soft' accepts rand dynamic array .size and .size()
// (IEEE 1800-2023 18.5.14).

module vlog_disable_soft_size1;
  class Packet;
    rand int payload[];

    constraint c_soft {
      soft payload.size() == 2;
    }
    constraint c_override {
      disable soft payload.size;
      payload.size() == 5;
    }
  endclass

  initial begin
    Packet p = new();
    if (!p.randomize())
      $fatal(1, "randomize failed");
    if (p.payload.size() !== 5)
      $fatal(1, "expected size 5, got %0d", p.payload.size());
    $display("PASSED");
  end
endmodule
