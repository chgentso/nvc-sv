// Exercise SVA-DFA simulation acceleration (layered bitvector path,
// non-layered multiplicity path, cover sequence, nested vacuity, disable iff,
// $assertcontrol, end-of-simulation flush) alongside interpreter fallback.
module sva_dfa1;
  logic clk = 0;
  logic rst = 0;
  logic a = 0, b = 0, c = 0, d = 0;
  logic [8:0] wide_v = 0;
  int cyc = 0;

  always #5 clk = ~clk;

  // 1. Layered DFA: bounded window implication
  p_layered: assert property (@(posedge clk) disable iff (rst)
    a |-> ##[1:3] b)
    $display("T%0d LAYERED PASS", cyc);
    else $display("T%0d LAYERED FAIL", cyc);

  // 2. Non-layered diamond DFA: two overlapping attempts fail on the same tick
  p_diamond: assert property (@(posedge clk) disable iff (rst)
    (a ##[0:1] b) |-> ##1 c)
    $display("T%0d DIAMOND PASS", cyc);
    else $display("T%0d DIAMOND FAIL", cyc);

  // 3. Non-layered cyclic DFA: unbounded delay with multiple simultaneous passes
  p_unb: assert property (@(posedge clk) disable iff (rst)
    a |-> ##[1:$] d)
    $display("T%0d UNB PASS", cyc);
    else $display("T%0d UNB FAIL", cyc);

  // 4. Nested implication vacuity (a |=> (b |-> c))
  p_vac: assert property (@(posedge clk)
    a |=> (b |-> c))
    $display("T%0d VAC PASS", cyc);
    else $display("T%0d VAC FAIL", cyc);

  // 5. Cover property (vacuous passes must NOT fire cover)
  c_prop: cover property (@(posedge clk) disable iff (rst)
    a |=> (b |-> c))
    $display("T%0d CPROP HIT", cyc);

  // 6. Cover sequence (continues across multiple matches of one attempt)
  c_seq: cover sequence (@(posedge clk) disable iff (rst)
    a ##[1:2] b)
    $display("T%0d CSEQ HIT", cyc);

  // 7. End-of-sim flush with delayed negated property (weak nexttime)
  p_eot_ok: assert property (@(posedge clk)
    nexttime (not (a ##1 b)))
    $display("T%0d EOTOK PASS", cyc);
    else $display("T%0d EOTOK FAIL", cyc);

  // 8. End-of-sim flush with followed-by (unfinished attempt fails at EOT)
  p_eot_fail: assert property (@(posedge clk)
    (a ##1 b) #-# c)
    $display("T%0d EOTFAIL PASS", cyc);
    else $display("T%0d EOTFAIL FAIL", cyc);

  // 9. Fallback: >8 distinct Boolean leaves
  p_fb_leaves: assert property (@(posedge clk)
    (wide_v[0] ##1 wide_v[1] ##1 wide_v[2] ##1 wide_v[3] ##1 wide_v[4]
     ##1 wide_v[5] ##1 wide_v[6] ##1 wide_v[7]) |-> wide_v[8])
    else $display("T%0d FBLEAVES FAIL", cyc);

  // 10. Fallback: strong sequence (liveness)
  p_fb_strong: assert property (@(posedge clk)
    a |-> strong(##[1:2] b))
    else $display("T%0d FBSTRONG FAIL", cyc);

  // 11. Fallback: local variable
  property p_lv;
    logic v;
    @(posedge clk) (a, v = b) |=> (c == v);
  endproperty
  p_fb_lv: assert property (p_lv)
    else $display("T%0d FBLV FAIL", cyc);

  task automatic step(input logic ra, input logic rb, input logic rc,
                      input logic rd, input logic rrst);
    @(negedge clk);
    cyc = cyc + 1;
    a = ra; b = rb; c = rc; d = rd; rst = rrst;
    wide_v = {5'b0, rd, rc, rb, ra};
  endtask

  initial begin
    // Diamond multiplicity: T1(a=1,b=0), T2(a=1,b=1), T3(c=0) -> 2 fails on T3
    step(1, 0, 0, 0, 0);
    step(1, 1, 0, 0, 0);
    step(0, 0, 0, 0, 0);
    // Unbounded multiplicity: d=1 resolves T1 and T2 attempts simultaneously
    step(0, 1, 1, 1, 0);
    // Nested vacuity: a=1 at T5, then b=0 at T6 (vacuous -> no c_prop hit!)
    step(1, 0, 0, 0, 0);
    step(0, 0, 0, 0, 0);
    // Disable iff clears pending attempts
    step(1, 0, 0, 0, 0);
    step(0, 0, 0, 0, 1);
    step(0, 0, 0, 0, 0);
    // $assertvacuousoff suppresses vacuous pass action on p_vac
    $assertvacuousoff;
    step(1, 0, 0, 0, 0);
    step(0, 0, 0, 0, 0);
    // $assertoff / $assertkill / $asserton
    step(1, 0, 0, 0, 0);
    $assertoff;
    step(1, 1, 0, 0, 0);
    $assertkill;
    step(0, 0, 0, 0, 0);
    $asserton;
    // Leave pending attempt at end-of-simulation to test EOT flush
    step(1, 0, 0, 0, 0);
    @(negedge clk);
    $finish;
  end
endmodule
