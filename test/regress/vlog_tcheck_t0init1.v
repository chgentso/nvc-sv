`timescale 1ns/100ps
// The first value a signal takes at time zero, out of x or z, is not an
// event for a timing check
module tccell (input r, d, c, en);
  reg [1:0] q;
  reg n_h, n_sh, n_s, n_rr, n_w, n_sk, n_c, n_p, n_l;
  always @* q = {d, d};
  specify
    $hold(posedge r, negedge d, 5, n_h);
    $setuphold(posedge r, negedge d, 1, 5, n_sh);
    $setup(d, posedge c, 5, n_s);
    $recrem(posedge r, posedge c, 1, 5, n_rr);
    $width(negedge c, 2, 0, n_w);
    $skew(posedge r, posedge c, 0.5, n_sk);
    // Conditions the table-driven stage does not take
    $hold(posedge r &&& (en ^ 1'b0), negedge d, 5, n_c);
    $hold(posedge q[1] &&& (en ^ 1'b0), negedge d, 5, n_p);
    $setup(d &&& (en ^ 1'b0), posedge c, 5, n_l);
  endspecify
  // Notifier changes after time zero: with --2state each of these blocks
  // also runs once at time zero
  integer nviol = 0;
  always @(n_h) if ($time > 0) nviol++;
  always @(n_sh) if ($time > 0) nviol++;
  always @(n_s) if ($time > 0) nviol++;
  always @(n_rr) if ($time > 0) nviol++;
  always @(n_w) if ($time > 0) nviol++;
  always @(n_sk) if ($time > 0) nviol++;
  always @(n_c) if ($time > 0) nviol++;
  always @(n_p) if ($time > 0) nviol++;
  always @(n_l) if ($time > 0) nviol++;
endmodule

module vlog_tcheck_t0init1;
  reg d1 = 1, c1 = 0;
  reg r2 = 0, d2 = 1, c2 = 1;

  // Reset tied high: its change to 1 at time zero is not a posedge
  tccell tied (.r(1'b1), .d(d1), .c(c1), .en(1'b1));

  // Real edges are still checked
  tccell real_ (.r(r2), .d(d2), .c(c2), .en(1'b1));

  initial begin
    #1 c1 = 1;                  // Within the limits of time zero
    #1 d1 = 0;
    #6 d2 = 0;                  // 8
    #2 r2 = 1;                  // 10
    d2 = 1;
    #2 d2 = 0;                  // 12: hold, setuphold, conditions
    #2 c2 = 0;                  // 14
    #1 c2 = 1;                  // 15: setup, width, skew
    #10;
    if (tied.nviol == 0 && real_.nviol == 8)
      $display("PASSED");
    else
      $display("FAILED %0d %0d", tied.nviol, real_.nviol);
    $finish;
  end
endmodule
