// The net an output port variable with a known start value drives has an
// event when the simulation starts, also when only event controls that
// read it through a hierarchical reference wait for it: from the parent
// (c2) and from another instance lowered after it (c1)
// (vlog_2state_href1.sh)
module v2h1_src (input clk, output reg q = 1'b1);
  always @(posedge clk) q <= ~q;
endmodule

module v2h1_dut (input clk, output o);
  v2h1_src s(clk, o);
endmodule

module v2h1_mon;
  integer c = 0;
  always @(posedge vlog_2state_href1.d.o) c = c + 1;
endmodule

module vlog_2state_href1;
  reg clk = 0;
  wire w;
  integer c2 = 0;
  v2h1_dut d(clk, w);
  v2h1_mon m();
  always @(posedge d.o) c2 = c2 + 1;
  initial begin
    #1 $display("c1=%0d c2=%0d", m.c, c2);
    $finish;
  end
endmodule
