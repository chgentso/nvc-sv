// Verify kernel-evaluated concurrent assertions with disable iff defer
// evaluation to the Observed region (IEEE 1800-2017 16.5.1 / 16.12), so:
//   1. A reset propagating in a later delta of the same time step as the
//      clock edge still suppresses the attempt (matching engine-owned C-cones).
//   2. A disable change in the Reactive region (program block) does not
//      retroactively suppress an attempt that was enabled in Observed.
module sva_disable_obs1_sub(input clk, input rst_n);
  reg valid;
  reg [7:0] a, b;

  CHECK_RST_RACE: assert property (@(negedge clk) disable iff (~rst_n)
    (valid ? (a == b) : 1'b1))
    else $fatal(1, "FAIL t=%0t clk=%b rst_n=%b valid=%b", $time, clk, rst_n, valid);
endmodule

module sva_disable_obs1_prog_sub(input clk, input rst_n, input valid, input [7:0] a, input [7:0] b, output reg saw_fail);
  CHECK_OBS_BEFORE_REAC: assert property (@(posedge clk) disable iff (~rst_n)
    (valid ? (a == b) : 1'b1))
    else saw_fail = 1'b1;
endmodule

program sva_disable_obs1_prog(input clk, output reg rst_n);
  initial begin
    rst_n = 1'b1;
    @(posedge clk);
    // Runs in Reactive: Observed already evaluated CHECK_OBS_BEFORE_REAC with rst_n=1
    rst_n = 1'b0;
    #10;
  end
endprogram

module sva_disable_obs1;
  reg clk, rst_n;
  reg c1;
  reg r1, r2, r3, r4;

  always @(clk) c1 <= clk;
  always @(rst_n) r1 <= rst_n;
  always @(r1) r2 <= r1;
  always @(r2) r3 <= r2;
  always @(r3) r4 <= r3;

  sva_disable_obs1_sub u_race(c1, r4);

  reg pclk = 1'b0;
  wire prst_n;
  wire saw_fail;
  sva_disable_obs1_prog u_prog(pclk, prst_n);
  sva_disable_obs1_prog_sub u_pchk(pclk, prst_n, 1'b1, 8'h01, 8'h02, saw_fail);

  initial begin
    #0;
    clk = 1'b0;
    rst_n = 1'b0;
    #5 pclk = 1'b1;
    #5;
    if (saw_fail !== 1'b1)
      $fatal(1, "FAIL expected Observed fail before Reactive disable, saw_fail=%b", saw_fail);
    $display("PASSED");
    $finish;
  end
endmodule
