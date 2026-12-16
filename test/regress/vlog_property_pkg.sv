package pkg;
  property p_ok(x);
    x == 1'b1;
  endproperty
  sequence s_hi(x);
    x == 1'b1;
  endsequence
  property p_inside;
    ($urandom(1) & 32'h0) inside {32'h0, 32'h1};
  endproperty
endpackage

module sub (input logic clk);
  assert property (@(posedge clk) pkg::p_inside);
endmodule

module vlog_property_pkg;
  logic clk = 0;
  logic v = 1;
  int cyc = 0;
  sub u_sub (.clk(clk));
  assert property (@(posedge clk) pkg::p_inside);
  assert property (@(posedge clk) pkg::p_ok(v));
  assert property (@(posedge clk) pkg::s_hi(v) |-> 1'b1);
  always #1 clk = ~clk;
  always @(posedge clk) begin
    cyc <= cyc + 1;
    if (cyc == 5) begin
      $display("PASSED");
      $finish;
    end
  end
endmodule
