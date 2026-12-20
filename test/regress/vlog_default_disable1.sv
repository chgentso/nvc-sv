// Scoped default disable iff (forward decl, generate block isolation, shadowing, $inferred_disable)
`timescale 1ns/1ns
module vlog_default_disable1;
  bit clk = 0;
  int cyc = 0;
  bit rst_mod = 1;
  int before_cnt = 0;
  int inf_cnt = 0;

  always #1 clk = ~clk;
  always_comb rst_mod = (cyc < 2);

  // Uses default disable iff declared later in the module
  assert property (@(posedge clk) 0) else before_cnt++;
  assert property (@(posedge clk) disable iff ($inferred_disable) 0) else inf_cnt++;

  default disable iff (rst_mod);

  generate
    begin : g_local
      bit rst_gen;
      int cnt = 0;
      always_comb rst_gen = (cyc < 4);
      default disable iff (rst_gen);
      assert property (@(posedge clk) 0) else cnt++;
    end
    begin : g_inherit
      bit rst_mod; // Shadows module rst_mod; must NOT inherit g_local's rst_gen
      int cnt = 0;
      always_comb rst_mod = (cyc < 6);
      assert property (@(posedge clk) 0) else cnt++;
    end
  endgenerate

  sub_no_def u_sub();

  always @(negedge clk) begin
    cyc++;
    if (cyc == 8) begin
      if (before_cnt != 6) $fatal(1, "before=%0d", before_cnt);
      if (inf_cnt != 6) $fatal(1, "inf=%0d", inf_cnt);
      if (g_local.cnt != 4) $fatal(1, "g_local=%0d", g_local.cnt);
      if (g_inherit.cnt != 6) $fatal(1, "g_inherit=%0d", g_inherit.cnt);
      $display("PASSED");
      $finish;
    end
  end
endmodule

module sub_no_def;
  initial if ($inferred_disable !== 0) $fatal(1, "expected 0");
endmodule
