// A subroutine argument of any direction can have a default value
// (IEEE 1800-2017 13.5.3), unlike an inout or ref port of a module
module svdefaultarg2;
  int shared = 5;
  int other = 1;
  int sink;

  task automatic bump(ref int r = shared);
    r = r + 10;
  endtask

  function automatic int peek(const ref int r = shared);
    return r;
  endfunction

  task automatic swap(inout int x = other);
    x = x * 3;
  endtask

  task automatic put(output int o = sink);
    o = 42;
  endtask

  initial begin
    bump();
    if (shared !== 15) $display("FAILED: shared=%0d", shared);
    bump(other);
    if (other !== 11) $display("FAILED: other=%0d", other);
    if (peek() !== 15) $display("FAILED: peek=%0d", peek());
    swap();
    if (other !== 33) $display("FAILED: swap other=%0d", other);
    put();
    if (sink !== 42) $display("FAILED: sink=%0d", sink);
    $display("PASSED");
  end
endmodule
