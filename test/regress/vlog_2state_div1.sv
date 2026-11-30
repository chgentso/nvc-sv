// Two-state division and modulus by zero and zero to a negative power
// (--2state=all): 0 for every width, in the kernel (--rtl-islands=off),
// the RTL islands and svsim (vlog_2state_div1.sh); four-state: x

module v2d_dut(input logic [111:0] a, input logic [111:0] b,
               input logic [7:0] n, input logic [7:0] d,
               input logic signed [7:0] sd, input logic signed [111:0] sb,
               output logic [111:0] q, output logic [111:0] r,
               output logic [7:0] q8, output logic [7:0] r8,
               output logic signed [111:0] sq, output logic signed [111:0] sr,
               output logic [7:0] e8, output logic [111:0] e);
   assign q = a / b;
   assign r = a % b;
   assign q8 = n / d;
   assign r8 = n % d;
   assign sq = sb / signed'(b);
   assign sr = sb % signed'(b);
   assign e8 = d ** sd;
   assign e = b ** sd;
endmodule

module vlog_2state_div1;
   logic [111:0] a, b, q, r, e;
   logic signed [111:0] sb, sq, sr;
   logic [7:0] n, d, q8, r8, e8;
   logic signed [7:0] sd;
   v2d_dut u(.*);
   initial begin
      a = 112'h1234; b = 0; n = 8'h34; d = 0; sd = -1; sb = -112'sd77;
      #1 $display("q=%h r=%h q8=%h r8=%h sq=%h sr=%h e8=%h e=%h",
                  q, r, q8, r8, sq, sr, e8, e);
      b = 112'h10; d = 8'h10;
      #1 $display("q=%h r=%h q8=%h r8=%h sq=%h sr=%h e8=%h e=%h",
                  q, r, q8, r8, sq, sr, e8, e);
   end
endmodule
