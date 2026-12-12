// IEEE 1800-2017 21.2.1.5: %v on a net driven by an initialized variable
// output port (alone on its net) must report St0/St1, not Hi0/Hi1.
`timescale 1ps/1ps
module sub(input wire clk, output logic [1:0] q = 2'b01);
  always @(posedge clk) q <= q + 1;
endmodule

module vlog_fmt_v_varport;
  logic clk = 0;
  wire [1:0] q;
  string s1, s0;

  always #500 clk = ~clk;
  sub u(.clk(clk), .q(q));

  initial begin
    #100;
    s1 = $sformatf("%v", q[1]);
    s0 = $sformatf("%v", q[0]);
    if (s1 != "St0" || s0 != "St1") begin
      $display("FAIL init: %s %s", s1, s0);
      $finish;
    end
    #500;
    s1 = $sformatf("%v", q[1]);
    s0 = $sformatf("%v", q[0]);
    if (s1 != "St1" || s0 != "St0") begin
      $display("FAIL clk: %s %s", s1, s0);
      $finish;
    end
    $display("PASSED");
    $finish;
  end
endmodule
