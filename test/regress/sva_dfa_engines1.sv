module sva_dfa_eng_dut (
  input  logic clk,
  input  logic rst,
  input  logic a,
  input  logic b,
  input  logic c,
  input  logic req,
  input  logic gnt,
  input  int   cyc,
  output logic q_out
);
  logic q;
  always_ff @(posedge clk) begin
    if (rst)
      q <= 1'b0;
    else
      q <= a ^ b ^ q;
  end
  assign q_out = q ^ c;

  // 1. Layered DFA with disable iff (both level and async mid-cycle pulse)
  ap_basic: assert property (@(posedge clk) disable iff (rst)
    (req && !gnt) |=> ##[1:3] gnt)
    $display("T%0d BASIC PASS", cyc);
    else $display("T%0d BASIC FAIL", cyc);

  // 2. Sampled value functions ($past, $rose, $fell, $stable, $changed)
  ap_past: assert property (@(posedge clk) disable iff (rst)
    $rose(a) |=> ($past(a, 1) && (!$fell(c) || $changed(b) || $stable(q))))
    $display("T%0d PAST PASS", cyc);
    else $display("T%0d PAST FAIL", cyc);

  // 3. Non-layered multiplicity DFA (overlapping diamond)
  ap_diamond: assert property (@(posedge clk) disable iff (rst)
    (a ##[0:1] b) |-> ##1 c)
    else $display("T%0d DIAMOND FAIL", cyc);

  // 4. Non-layered cyclic DFA (unbounded delay)
  ap_unb: assert property (@(posedge clk) disable iff (rst)
    (req && !gnt) |-> ##[1:$] gnt)
    $display("T%0d UNB PASS", cyc);
    else $display("T%0d UNB FAIL", cyc);

  // 5. Cover property (non-vacuous hits)
  cp_prop: cover property (@(posedge clk) disable iff (rst)
    a ##1 b ##[1:2] c)
    $display("T%0d CPROP HIT", cyc);

  // 6. Vacuous nested implication in cover property (must NOT hit when vacuous)
  cp_vac: cover property (@(posedge clk) disable iff (rst)
    (a |-> (b |-> c)))
    $display("T%0d CVAC HIT", cyc);

  // 7. Cover sequence
  cs_seq: cover sequence (@(posedge clk) disable iff (rst)
    (a ##1 b))
    $display("T%0d CSEQ HIT", cyc);

  // 8. End-of-sim flush with followed-by (DFA-compiled)
  ap_eot: assert property (@(posedge clk) disable iff (rst)
    (req && c) #-# gnt)
    $display("T%0d EOT PASS", cyc);
    else $display("T%0d EOT FAIL", cyc);

  // 9. Ineligible local-variable property (coexisting kernel fallback)
  property p_lv_fb;
    logic v;
    @(posedge clk) disable iff (rst) (a, v = b) |=> (c == v);
  endproperty
  ap_lv_fb: assert property (p_lv_fb)
    $display("T%0d LV PASS", cyc);
    else $display("T%0d LV FAIL", cyc);

  // 10. Overlapping cover property with zero-length repetition [*0:2] (fused in svcore)
  cp_ovl_rep0: cover property (@(posedge clk) disable iff (rst)
    (req && !gnt) ##1 (req && !gnt)[*0:2] ##1 gnt)
    $display("T%0d OVL_COV HIT", cyc);

  // 11. Overlapping non-layered assert property with ##[1:3] (fused in svcore)
  ap_ovl_range: assert property (@(posedge clk) disable iff (rst)
    first_match(a ##[1:3] b) |-> ##1 c)
    $display("T%0d OVL_RANGE PASS", cyc);
    else $display("T%0d OVL_RANGE FAIL", cyc);
endmodule

module sva_dfa_engines1;
  logic clk = 0;
  logic rst = 0;
  logic a = 0, b = 0, c = 0, req = 0, gnt = 0;
  logic q_out;
  int cyc = 0;
  int c_ovl_cov = 0;
  int n_ovl_pass = 0, n_ovl_fail = 0;

  always #5 clk = ~clk;

  // Overlapping [*0:2] cover and ##[1:3] assert with counter action blocks
  cp_tb_rep0: cover property (@(posedge clk) disable iff (rst)
    (req && !gnt) ##1 (req && !gnt)[*0:2] ##1 gnt)
    c_ovl_cov++;

  ap_tb_range: assert property (@(posedge clk) disable iff (rst)
    first_match(a ##[1:3] b) |-> ##1 c)
    n_ovl_pass++;
    else n_ovl_fail++;

  sva_dfa_eng_dut u_dut (
    .clk   (clk),
    .rst   (rst),
    .a     (a),
    .b     (b),
    .c     (c),
    .req   (req),
    .gnt   (gnt),
    .cyc   (cyc),
    .q_out (q_out)
  );

  task automatic step(input int n, input logic va, input logic vb, input logic vc,
                      input logic vreq, input logic vgnt, input logic vrst);
    @(negedge clk);
    cyc = n; a = va; b = vb; c = vc; req = vreq; gnt = vgnt; rst = vrst;
  endtask

  initial begin
    // Phase 1: reset & basic pass/fail + $past/$rose/$fell + diamond multiplicity
    step(0,  0, 0, 0, 0, 0, 1);
    step(1,  0, 0, 0, 0, 0, 0);
    step(2,  1, 0, 1, 1, 0, 0);  // $rose(a), req=1
    step(3,  1, 1, 0, 0, 0, 0);  // a=1, b=1 -> diamond + cseq
    step(4,  0, 1, 1, 0, 1, 0);  // gnt=1 -> basic pass, cprop hit
    step(5,  1, 1, 0, 1, 0, 0);  // req=1
    step(6,  1, 1, 0, 0, 0, 0);  // diamond fail (c=0)
    step(7,  0, 1, 0, 0, 0, 0);
    step(8,  0, 0, 0, 0, 0, 0);  // basic fail (no gnt within 3)

    // Phase 2: async mid-cycle disable iff pulse (rst glitches high then low before posedge)
    step(9,  1, 0, 0, 1, 0, 0);
    #1 rst = 1;
    #1 rst = 0;
    step(10, 0, 0, 0, 0, 0, 0);
    step(11, 0, 0, 0, 0, 0, 0);
    step(12, 0, 0, 0, 0, 0, 0);

    // Phase 3: $assertcontrol ($assertvacuousoff, $assertpassoff, $assertoff, $assertkill, $asserton)
    $assertvacuousoff;
    step(13, 0, 0, 0, 0, 0, 0);
    $assertpassoff;
    step(14, 1, 1, 1, 1, 0, 0);
    step(15, 0, 1, 1, 0, 1, 0);
    $assertpasson;
    $assertoff;
    step(16, 1, 1, 0, 1, 0, 0);
    step(17, 0, 1, 0, 0, 0, 0);
    $asserton;
    step(18, 1, 0, 0, 1, 0, 0);
    $assertkill;
    step(19, 0, 0, 0, 0, 0, 0);
    $asserton;

    // Phase 4: overlapping [*0:2] cover (3 attempts match same gnt tick + 1-cycle [*0])
    // and overlapping ##[1:3] assert (3 attempts collide on same b tick -> 3 passes, then 3 fails)
    step(20, 1, 0, 0, 1, 0, 0);  // req=1, a=1 (attempt 1)
    step(21, 1, 0, 0, 1, 0, 0);  // req=1, a=1 (attempt 2)
    step(22, 1, 0, 0, 1, 0, 0);  // req=1, a=1 (attempt 3)
    step(23, 0, 1, 0, 0, 1, 0);  // gnt=1 -> 3 [*0:2] cover hits; b=1 -> 3 ##[1:3] matches
    step(24, 1, 0, 1, 1, 0, 0);  // c=1 -> 3 ##[1:3] non-vac passes; req=1 (1-cycle [*0]), a=1
    step(25, 1, 0, 0, 0, 1, 0);  // gnt=1 -> 1 [*0] cover hit; a=1
    step(26, 1, 0, 0, 0, 0, 0);  // a=1
    step(27, 0, 1, 0, 0, 0, 0);  // b=1 -> 3 ##[1:3] matches
    step(28, 0, 0, 0, 0, 0, 0);  // c=0 -> 3 ##[1:3] fails

    // Phase 5: trigger strong property right before $finish (must flush fail at end-of-sim)
    step(29, 0, 0, 1, 1, 0, 0);
    step(30, 0, 0, 0, 0, 0, 0);
    @(negedge clk);
    $display("FINAL q=%b ovl_cov=%0d ovl_pass=%0d ovl_fail=%0d",
             q_out, c_ovl_cov, n_ovl_pass, n_ovl_fail);
    if (c_ovl_cov < 4 || n_ovl_pass < 3 || n_ovl_fail < 3)
      $fatal(1, "unexpected overlapping counts cov=%0d pass=%0d fail=%0d",
             c_ovl_cov, n_ovl_pass, n_ovl_fail);
    $finish;
  end
endmodule
