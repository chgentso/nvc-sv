// Verify extern class method prototypes may omit argument names supplied by
// the out-of-block method definition (IEEE 1800-2017 8.24).

module vlog_class_proto_unnamed1;
  class Acc;
    int total;
    function new();
      total = 0;
    endfunction
    extern function void add(int, logic);
  endclass

  function void Acc::add(int delta, logic en);
    if (en)
      total += delta;
  endfunction

  initial begin
    Acc a = new();
    a.add(10, 1'b1);
    a.add(5, 1'b0);
    a.add(7, 1'b1);
    if (a.total !== 17)
      $fatal(1, "expected 17, got %0d", a.total);
    $display("PASSED");
  end
endmodule
