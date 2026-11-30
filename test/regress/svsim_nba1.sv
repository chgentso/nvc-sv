// Two non-blocking assignments to a register in one time step, the second
// restoring the old value, are two update events (IEEE 1800-2017 10.4.2)
// even when the register is written by a process that stays in the kernel
// (a kernel reader of a register assigned twice).  An always @* block
// waiting on bits of it runs: with x inputs its outputs are 0000000x, not
// the initial xxxxxxxx they keep if it never runs

module svsim_nba1_dut(input logic clk, output logic [7:0] s);
  logic [29:0] r;
  always @* begin
    s = 8'bx;
    if (r[9:2] < 8'd3) s = 8'd1; else s = 8'(r[9:2] < 8'd9);
  end
  always @(r) $display("%0t r=%b", $time, r[3:0]);   // A kernel reader
  always_ff @(negedge clk) begin
    r <= 30'd20;
    r <= 30'bx;
  end
endmodule

module svsim_nba1;
  logic clk = 0;
  wire [7:0] s;
  svsim_nba1_dut d(clk, s);
  always #5 clk = ~clk;
  initial begin
    repeat (4) #10 $display("%0t s=%b", $time, s);
    $finish;
  end
endmodule
