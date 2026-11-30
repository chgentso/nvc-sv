// Intermediate values of a division by zero with --2state=all: the
// quotient is 0 and so its complement is all ones, in the kernel (the
// testbench statements, --rtl-islands=off), the RTL islands and svsim
// (vlog_2state_div2.sh); four-state: x

module v2e_dut(input logic [7:0] a, input logic [7:0] b,
               input logic signed [7:0] sd,
               output logic [7:0] q, output logic [7:0] r,
               output logic [7:0] e);
   assign q = ~(a / b);
   assign r = ~(a % b);
   assign e = ~(b ** sd);
endmodule

module vlog_2state_div2;
   logic [7:0] a, b, q, r, e, kq, kr, ke;
   logic signed [7:0] sd;
   v2e_dut u(.*);
   initial begin
      a = 8'h34; b = 0; sd = -1;
      #1;
      kq = ~(a / b);
      kr = ~(a % b);
      ke = ~(b ** sd);
      $display("q=%h r=%h e=%h kq=%h kr=%h ke=%h", q, r, e, kq, kr, ke);
      b = 8'h10; sd = 1;
      #1;
      kq = ~(a / b);
      kr = ~(a % b);
      ke = ~(b ** sd);
      $display("q=%h r=%h e=%h kq=%h kr=%h ke=%h", q, r, e, kq, kr, ke);
   end
endmodule
