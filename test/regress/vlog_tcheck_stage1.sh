set -xe

# Table-driven C timing-check stage (rt_tcheck_stage_t):
# - All 9 check kinds ($setup, $hold, $setuphold, $recovery, $removal,
#   $recrem, $width with threshold, $period, $skew)
# - &&& conditions (scalar, negated, AND/OR, ==/===/!=/!==, 4-state x/z)
# - Notifier toggling (x->0, 0->1, 1->0, z->z)
# - Shared module bodies with per-instance SDF limits (inert 0-limit,
#   positive activation, negative $setuphold with delayed signals)
# - Separate -e/-r persistence, --no-timing-checks, and 3-engine parity.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >stage.sv <<'EOF2'
`timescale 1ns/1ps

module leaf_sh (output reg q, output wire n_out, input clk, d, en, en2);
  wire dclk, dd;
  reg ntf;
  assign n_out = ntf;
  always @(posedge dclk) q <= dd;
  specify
    $setuphold(posedge clk &&& en, d &&& ~en2, 0, 0, ntf,,, dclk, dd);
  endspecify
endmodule

module leaf_all (output [6:0] nv, input clk, d, rst, p, s1, s2, c1, c2);
  reg n_su = 1'bx, n_hd = 1'b0, n_rc = 1'b0, n_rm = 1'b0;
  reg n_wd = 1'b0, n_pd = 1'b0, n_sk = 1'bz;
  assign nv = {n_sk, n_pd, n_wd, n_rm, n_rc, n_hd, n_su};
  specify
    $setup(d, posedge clk &&& (c1 == 1'b1 & ~c2), 2, n_su);
    $hold(posedge clk, d &&& (c1 !== 1'b0), 2, n_hd);
    $recovery(posedge rst, posedge clk, 3, n_rc);
    $removal(posedge rst, posedge clk, 2, n_rm);
    $width(posedge p &&& (c1 | c2), 5, 2, n_wd);
    $period(posedge p, 10, n_pd);
    $skew(posedge s1, posedge s2, 3, n_sk);
  endspecify
endmodule

module leaf_rr (output reg q, output wire n_out, input clk, rst);
  wire dclk, drst;
  reg ntf = 1'b0;
  assign n_out = ntf;
  always @(posedge dclk or negedge drst)
    if (!drst) q <= 1'b0;
    else q <= 1'b1;
  specify
    $recrem(posedge rst, posedge clk, 4, 2, ntf,,, drst, dclk);
  endspecify
endmodule

module tb;
  reg clk = 0, d = 0, en = 1, en2 = 0;
  reg rst = 0, p = 0, s1 = 0, s2 = 0, c1 = 1, c2 = 0;
  wire q0, q1, q2, n0, n1, n2, qr, nr;
  wire [6:0] nv;

  // Shared body leaf_sh: u0 stays 0/0 (inert), u1 gets +3/+2, u2 gets +4/-1
  leaf_sh u0 (q0, n0, clk, d, en, en2);
  leaf_sh u1 (q1, n1, clk, d, en, en2);
  leaf_sh u2 (q2, n2, clk, d, en, en2);
  leaf_all ua (nv, clk, d, rst, p, s1, s2, c1, c2);
  leaf_rr  ur (qr, nr, clk, rst);

  always @(n0 or n1 or n2 or nv or nr)
    $display("N %0t n0=%b n1=%b n2=%b nr=%b nv=%b", $time, n0, n1, n2, nr, nv);

  initial begin
    // Exercise x/z in &&& condition (must NOT fire when en=x or en2=x)
    #10 en = 1'bx; d = 1;
    #1  clk = 1;
    #1  d = 0;
    #8  clk = 0; en = 1'b1; en2 = 1'b0;

    // Setup violation on u1/u2/ua (d changes 2ns before posedge clk -> u2 window (-4,-1))
    #8  d = 1;
    #2  clk = 1;
    // Hold violation on u1/ua (d changes 1ns after posedge clk; u2 hold=-1)
    #1  d = 0;
    #9  clk = 0;
    // Setup violation on ua (d changes 1ns before posedge clk -> ua setup=2)
    #9  d = 1;
    #1  clk = 1;
    #10 clk = 0;

    // Recovery & recrem violation (rst rises 1ns before posedge clk)
    #9  rst = 1;
    #1  clk = 1;
    // Removal violation (rst rises 1ns after posedge clk)
    #5  rst = 0;
    #4  clk = 0;
    #10 clk = 1;
    #1  rst = 1;
    #9  clk = 0;

    // $width: 1ns pulse <= threshold(2) must NOT fire; 3ns pulse (<5, >2) fires
    #10 p = 1; #1 p = 0;
    #10 p = 1; #3 p = 0;
    // $period: second posedge 6ns after previous (<10) fires
    #3  p = 1; #5 p = 0;

    // $skew: s2 rises 5ns after s1 (>3) fires; n_sk starts z so stays z
    #10 s1 = 1; #5 s2 = 1;

    #20 $finish;
  end
endmodule
EOF2

cat >stage.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (TIMESCALE 1ns)
  (CELL
    (CELLTYPE "leaf_sh")
    (INSTANCE u1)
    (TIMINGCHECK
      (SETUPHOLD (COND ~en2 d) (COND en (posedge clk)) (3) (2))
    )
  )
  (CELL
    (CELLTYPE "leaf_sh")
    (INSTANCE u2)
    (TIMINGCHECK
      (SETUPHOLD (COND ~en2 d) (COND en (posedge clk)) (4) (-1))
    )
  )
)
EOF2

run_eng() {
  local tag=$1; shift
  nvc --work=w_$tag -a stage.sv
  nvc --work=w_$tag -e "$@" --sdf tb=stage.sdf tb
  nvc --work=w_$tag -r tb >$tag.raw 2>&1 || true
  grep -E '^(N |\*\* Error:.*timing check violation:|.*Note: instance)' $tag.raw \
    | sed 's/+[0-9]*:/:/' >$tag.sum
}

run_eng off  --rtl-islands=off
run_eng auto --sv-engine=auto
run_eng fast --sv-engine=fast

diff -u off.sum auto.sum
diff -u off.sum fast.sum

# Verify violations actually fired across check kinds and u0 stayed inert
grep -q 'timing check violation: \$setuphold' off.sum
grep -q 'timing check violation: \$setup(' off.sum
grep -q 'timing check violation: \$hold(' off.sum
grep -q 'timing check violation: \$recovery(' off.sum
grep -q 'timing check violation: \$removal(' off.sum
grep -q 'timing check violation: \$recrem(' off.sum
grep -q 'timing check violation: \$width(' off.sum
grep -q 'timing check violation: \$period(' off.sum
grep -q 'timing check violation: \$skew(' off.sum
! grep -q "instance ':tb:u0'" off.sum
grep -q "instance ':tb:u1'" off.sum
grep -q "instance ':tb:u2'" off.sum

# Verify --no-timing-checks produces zero violations
nvc --work=w_no -a stage.sv
nvc --work=w_no -e --no-timing-checks --sdf tb=stage.sdf tb
nvc --work=w_no -r tb >no.raw 2>&1
! grep -q 'timing check violation:' no.raw
