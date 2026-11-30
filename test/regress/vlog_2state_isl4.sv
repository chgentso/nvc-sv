// --2state=islands: a process the RTL islands leave to the kernel computes
// with two-state values like a cone of the SV engine (vlog_2state_isl4.sh):
// an x literal is 0, and a division by zero is 0 whatever the divisor is

module v2k_dut (input logic [1:0] i0, output logic [7:0] q0, output logic [7:0] q1,
                output logic [7:0] q2, output logic [7:0] q3);
  assign q0 = ~(8'h34 / {i0[1:1]});
  assign q1 = ~(8'h34 / (i0[1:1] ? 1'b0 : 1'b1));
  assign q2 = (7'bxxxxxxx < {1'b0, i0, 1'b0}) ? 8'd1 : 8'd2;
  assign q3 = ~(8'h34 % {i0[1:1]});
  always @(q0 or q1 or q2 or q3)
    $display("q0=%h q1=%h q2=%h q3=%h t=%0t", q0, q1, q2, q3, $time);
endmodule

module vlog_2state_isl4;
  logic [1:0] i0;
  wire [7:0] q0, q1, q2, q3;
  v2k_dut u(.i0(i0), .q0(q0), .q1(q1), .q2(q2), .q3(q3));
  initial begin
    #2 i0 = 2'b01;
    #2 i0 = 2'b10;
    #2 i0 = 2'b00;
    #2 i0 = 2'bxz;
    #2 $finish;
  end
endmodule
