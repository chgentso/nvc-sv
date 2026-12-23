// Test typedef referencing a type declared inside a generic interface.modport
// port, resolved per-instance at elaboration.
interface bus_if #(parameter int W = 4);
  typedef logic [W-1:0] word_t;
  word_t d;
  modport consumer(input d);
endinterface

module reader #(parameter int EXP_W) (
  interface.consumer port,
  output int ok
);
  typedef port.word_t local_word_t;
  local_word_t mask = '1;

  initial begin
    ok = 0;
    if ($bits(local_word_t) !== EXP_W || $bits(mask) !== EXP_W) begin
      $display("FAILED: bits=%0d exp=%0d", $bits(local_word_t), EXP_W);
      $stop;
    end
    if (mask !== {EXP_W{1'b1}}) begin
      $display("FAILED: mask=%b", mask);
      $stop;
    end
    ok = 1;
  end
endmodule

module vlog_iface_generic_typedef1;
  bus_if #(4)  b4 ();
  bus_if #(12) b12 ();
  int ok4, ok12;

  reader #(4)  u4  (.port(b4.consumer),  .ok(ok4));
  reader #(12) u12 (.port(b12.consumer), .ok(ok12));

  initial begin
    #1;
    if (ok4 === 1 && ok12 === 1)
      $display("PASSED");
    else
      $display("FAILED: ok4=%0d ok12=%0d", ok4, ok12);
  end
endmodule
