// --2state=islands is defined per net, whichever engine runs the process
// (vlog_2state_isl1.sh): a variable only RTL processes write starts at 0,
// and the signals read by a process the SV engine leaves to the kernel
// (a flip-flop whose overwritten nonblocking assignment a monitor sees)
// are two-state as in the RTL islands

module v2i_dut (input logic clk, output logic [7:0] q);
  logic [7:0] r0;
  logic [7:0] r1;       // Never written: x in four-state
  logic [3:0] r2;
  logic [10:0] u;       // Never written
  always_ff @(posedge clk) begin
    r0 <= r1;
    r0[3:2] <= 2'b00;
  end
  always_ff @(posedge clk) begin
    if ({1'b0, u})
      r2 <= 4'd9;
  end
  assign q = r0 | {4'b0, r2};
  always @(r0) $display("r0=%b t=%0t", r0, $time);
  always @(r2) $display("r2=%b t=%0t", r2, $time);
endmodule

module vlog_2state_isl1;
  logic clk = 0;
  logic [7:0] q;
  v2i_dut u(.clk(clk), .q(q));
  initial begin
    #5 clk = 1; #5 clk = 0; #5 clk = 1; #5;
    $display("q=%b", q);
    $finish;
  end
endmodule
