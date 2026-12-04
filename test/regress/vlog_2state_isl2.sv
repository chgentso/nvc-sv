// --2state=islands: a continuous assignment that the RTL islands leave to the
// kernel (its output is read by a monitor) is two-state like the cone svsim
// builds for it (vlog_2state_isl2.sh): x and z inputs read as 0, and the
// variables it writes have an event at time zero like nets

module v2j_dut (input logic clk, input logic [7:0] i0, output logic [7:0] o0);
  typedef struct packed { logic [3:0] f0; logic [3:0] f1; } st_t;
  st_t s0;
  logic [7:0] s1;
  logic [7:0] r0;
  assign s0 = i0 & 8'h0f;
  assign s1 = i0 + 1;
  always_ff @(posedge clk) r0 <= s0 + s1;
  assign o0 = r0;
  always @(s0) $display("s0=%b t=%0t", s0, $time);
  always @(s1) $display("s1=%b t=%0t", s1, $time);
  always @(r0) $display("r0=%b t=%0t", r0, $time);
endmodule

module vlog_2state_isl2;
  logic clk;
  logic [7:0] i0;
  wire [7:0] o0;
  v2j_dut u(.clk(clk), .i0(i0), .o0(o0));
  initial begin #1 clk = 0; #9 clk = 1; forever #10 clk = ~clk; end
  initial begin
    #1 $display("t1 s0=%b s1=%b", u.s0, u.s1);
    #1 i0 = 8'h00;
    #20 i0 = 8'h13;
    #20 i0 = 8'bz1x;
    #20 $display("o0=%b", o0);
    $finish;
  end
endmodule
