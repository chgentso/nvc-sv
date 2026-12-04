// An engine-owned always_comb report must resume from its zero-sensitivity
// wait in a block of its own (a resume block is a process entry point)
module comb_resume_dut (input logic [1:0] a, output logic y);
   assign y = ^a;
   always_comb assert (a != 2'b11) else $display("bad a=%b @%0t", a, $time);
endmodule

module vlog_comb_resume1;
   logic [1:0] a = 2'b00;
   logic       y;

   comb_resume_dut u (.a, .y);

   initial begin
      #1 a = 2'b01;
      #1 a = 2'b11;
      #1 a = 2'b10;
      #1 a = 2'b11;
      #1;
      if (y !== 1'b0) $display("FAILED y=%b", y);
      else $display("PASSED");
   end
endmodule
