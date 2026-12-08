set -xe

# SDF lane A3: per-instance timing-check limits on shared module bodies,
# SETUP/HOLD/SETUPHOLD/RECOVERY/REMOVAL/RECREM/WIDTH/PERIOD/SKEW,
# zero-limit specify checks activated by SDF, negative limits on
# $setuphold and $recrem (delayed signals via vlog_dly_solve), INCREMENT,
# separate -e/-r persistence, --sdf/--sdf-records/$sdf_annotate,
# 3-engine parity, and --no-timing-checks.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >cells.sv <<'EOF2'
`timescale 1ns/1ps

// Basic checks with zero source limits (inert unless SDF activates them)
module t_zero (output reg q, output [4:0] v, input c, d, r);
  reg n0 = 0, n1 = 0, n2 = 0, n3 = 0, n4 = 0;
  assign v = {n4, n3, n2, n1, n0};
  always @(posedge c) q <= d;
  specify
    $setup(d, posedge c, 0, n0);
    $hold(posedge c, d, 0, n1);
    $width(posedge c, 0, 0, n2);
    $period(posedge c, 0, n3);
    $skew(posedge c, d, 100, n4);
  endspecify
endmodule

// Recovery / removal / recrem cell with delayed signals for negative limits
module t_rec (output reg q, output [2:0] v, input c, d, r);
  wire dr, dc;
  reg n0 = 0, n1 = 0, n2 = 0;
  assign v = {n2, n1, n0};
  always @(posedge dc or negedge dr)
    if (!dr) q <= 1'b0;
    else     q <= d;
  specify
    $recovery(negedge r, posedge c, 0, n0);
    $removal(negedge r, posedge c, 0, n1);
    $recrem(negedge r, posedge c, 0, 0, n2, , , dr, dc);
  endspecify
endmodule

// Setuphold cell with delayed clock/data for negative limits
module t_sh (output reg q, output v, input c, d);
  wire dc, dd;
  reg n0 = 0;
  assign v = n0;
  always @(posedge dc) q <= dd;
  specify
    $setuphold(posedge c, d, 0.2, 0.1, n0, , , dc, dd);
  endspecify
endmodule
EOF2

cat >tb.sv <<'EOF2'
`timescale 1ns/1ps

module top;
  reg c = 0, d = 0, r = 1;
  wire qz0, qz1, qz2;
  wire [4:0] vz0, vz1, vz2;
  wire qr0, qr1, qr2;
  wire [2:0] vr0, vr1, vr2;
  wire qs0, qs1, qs2, qs3;
  wire vs0, vs1, vs2, vs3;

  // Shared t_zero: u_z0 unannotated (all zero -> silent except skew=100),
  // u_z1 tight limits, u_z2 wide limits + INCREMENT
  t_zero u_z0 (.q(qz0), .v(vz0), .c(c), .d(d), .r(r));
  t_zero u_z1 (.q(qz1), .v(vz1), .c(c), .d(d), .r(r));
  t_zero u_z2 (.q(qz2), .v(vz2), .c(c), .d(d), .r(r));

  // Shared t_rec: u_r0 unannotated, u_r1 positive rec/rem, u_r2 negative recrem
  t_rec u_r0 (.q(qr0), .v(vr0), .c(c), .d(d), .r(r));
  t_rec u_r1 (.q(qr1), .v(vr1), .c(c), .d(d), .r(r));
  t_rec u_r2 (.q(qr2), .v(vr2), .c(c), .d(d), .r(r));

  // Shared t_sh: u_s0 unannotated (0.2, 0.1), u_s1 neg setup (-3, 4),
  // u_s2 neg hold (4, -2), u_s3 INCREMENT to neg setup (-1, 3)
  t_sh u_s0 (.q(qs0), .v(vs0), .c(c), .d(d));
  t_sh u_s1 (.q(qs1), .v(vs1), .c(c), .d(d));
  t_sh u_s2 (.q(qs2), .v(vs2), .c(c), .d(d));
  t_sh u_s3 (.q(qs3), .v(vs3), .c(c), .d(d));

  always @(qs0 or qs1 or qs2 or qs3)
    $display("%0.3f qs=%b%b%b%b", $realtime, qs3, qs2, qs1, qs0);
  always @(qr0 or qr1 or qr2)
    $display("%0.3f qr=%b%b%b", $realtime, qr2, qr1, qr0);

  initial begin
    // 1. Setup/hold/width/period/skew + negative setuphold test
    #10 d = 1;
    #2  c = 1;          // d->c = 2ns: violates u_z2 setup(3), not u_z1(1)
    #1.5 d = 0;         // c->d = 1.5ns: violates u_z2 hold(2), seen by u_s1 (dc dly 3ns)!
    #1.5 c = 0;         // pulse width = 3ns: violates u_z2 width(4), not u_z1(2)
    #5   c = 1;         // period = 8ns: violates u_z2 period(10), not u_z1(6)
    #4   d = 1;         // skew c->d = 4ns: violates u_z1 skew(3), not u_z2(5)
    #4   c = 0;

    // 2. Negative hold on u_s2 (dd delayed by 2ns): d changes 1.5ns before c
    #10  d = 0;
    #1.5 c = 1;         // u_s2 samples old d=1 (delayed by 2ns), u_s0 samples d=0
    #5   c = 0;

    // 3. Recovery / removal / negative recrem test
    #10  d = 1;
    #2   r = 0;         // negedge r
    #2   c = 1;         // r->c = 2ns: violates u_r1 recovery(3); u_r2 has rec=-1, rem=3 -> dc delayed 1ns
    #5   c = 0; r = 1;

    #10 $display("FINAL vz=%b_%b_%b vr=%b_%b_%b vs=%b%b%b%b qs=%b%b%b%b qr=%b%b%b",
                 vz2, vz1, vz0, vr2, vr1, vr0,
                 vs3, vs2, vs1, vs0, qs3, qs2, qs1, qs0, qr2, qr1, qr0);
    $finish;
  end
endmodule
EOF2

cat >ann.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DIVIDER /)
  (TIMESCALE 1ns)
  (CELL (CELLTYPE "t_zero") (INSTANCE u_z1)
    (TIMINGCHECK
      (SETUP d (posedge c) (1))
      (HOLD d (posedge c) (1))
      (WIDTH (posedge c) (2))
      (PERIOD (posedge c) (6))
      (SKEW d (posedge c) (3))))
  (CELL (CELLTYPE "t_zero") (INSTANCE u_z2)
    (TIMINGCHECK
      (SETUP d (posedge c) (3))
      (HOLD d (posedge c) (2))
      (WIDTH (posedge c) (4))
      (PERIOD (posedge c) (10))
      (SKEW d (posedge c) (5))))
  (CELL (CELLTYPE "t_rec") (INSTANCE u_r1)
    (TIMINGCHECK
      (RECOVERY (posedge c) (negedge r) (3))
      (REMOVAL (posedge c) (negedge r) (2))
      (RECREM (posedge c) (negedge r) (3) (2))))
  (CELL (CELLTYPE "t_rec") (INSTANCE u_r2)
    (TIMINGCHECK
      (RECREM (posedge c) (negedge r) (-1) (3))))
  (CELL (CELLTYPE "t_sh") (INSTANCE u_s1)
    (TIMINGCHECK
      (SETUPHOLD d (posedge c) (-3) (4))))
  (CELL (CELLTYPE "t_sh") (INSTANCE u_s2)
    (TIMINGCHECK
      (SETUPHOLD d (posedge c) (4) (-2))))
  (CELL (CELLTYPE "t_sh") (INSTANCE u_s3)
    (TIMINGCHECK
      (SETUPHOLD d (posedge c) (-1) (3))))
)
EOF2

cat >inc.rec <<'EOF2'
# Test INCREMENT in file order on TCHECK records (including negative result
# on $setuphold)
I W_INC.top.u_z1
T 0 A 1000000
T 1 A 1000000
T 2 A 2000000
T 3 A 6000000
T 4 A 3000000
I W_INC.top.u_z2
T 0 A 2000000
T 0 I 1000000
T 1 A 2000000
T 2 A 4000000
T 3 A 10000000
T 4 A 5000000
I W_INC.top.u_r1
T 0 A 3000000
T 1 A 2000000
T 2 A 3000000 2000000
I W_INC.top.u_r2
T 2 A -1000000 3000000
I W_INC.top.u_s1
T 0 A -3000000 4000000
I W_INC.top.u_s2
T 0 A 4000000 -2000000
I W_INC.top.u_s3
T 0 A 1000000 2000000
T 0 I -2000000 1000000
EOF2

cat >tb_call.sv <<'EOF2'
`timescale 1ns/1ps

module top_call;
  top u_top ();
  initial $sdf_annotate("ann.sdf", u_top);
endmodule
EOF2

norm() {
  # Keep violation summary lines, qs/qr events, and FINAL line (ignore delta/source path)
  grep -E '(timing check violation:|instance .*:u_|^[0-9]+\.[0-9]+ q[sr]=|^FINAL )' "$1" \
    | sed -E 's/\*\* Error: ([0-9a-zA-Z.]+)\+[0-9]+:/ERR \1:/' \
    | sort
}

# 1. Separate -e and -r in all 3 engines + default, plus dump records
nvc --work=w_off -a cells.sv tb.sv
nvc --work=w_off -e --rtl-islands=off --sdf=ann.sdf --dump-sdf-records top > rec.txt
nvc --work=w_off -r top > off.raw 2>&1 || true

nvc --work=w_isl -a cells.sv tb.sv
nvc --work=w_isl -e --sv-engine=islands --sdf=ann.sdf top
nvc --work=w_isl -r top > isl.raw 2>&1 || true

nvc --work=w_fast -a cells.sv tb.sv
nvc --work=w_fast -e --sv-engine=fast --sdf=ann.sdf top
nvc --work=w_fast -r top > fast.raw 2>&1 || true

nvc --work=w_auto -a cells.sv tb.sv
nvc --work=w_auto -e --sdf=ann.sdf top
nvc --work=w_auto -r top > auto.raw 2>&1 || true

norm off.raw  > off.txt
norm isl.raw  > isl.txt
norm fast.raw > fast.txt
norm auto.raw > auto.txt

diff -u off.txt isl.txt
diff -u off.txt fast.txt
diff -u off.txt auto.txt

# 2. Verify key per-instance and negative-limit behaviors
# u_z0 (unannotated, all-zero limits) must NOT violate; u_z2 MUST violate setup/hold/width/period; u_z1 MUST violate skew
! grep -q ":u_z0'" off.raw
grep -q "timing check violation: \$setup(" off.raw
grep -q "timing check violation: \$hold(" off.raw
grep -q "timing check violation: \$width(" off.raw
grep -q "timing check violation: \$period(" off.raw
grep -q "timing check violation: \$skew(" off.raw
grep -q "timing check violation: \$recovery(" off.raw
grep -q "timing check violation: \$recrem(" off.raw
grep -q "timing check violation: \$setuphold(" off.raw

# u_s1 (neg setup -3ns -> dc delayed 3ns) sees d=0 at t=15ns (after d->0 at t=13.5ns),
# while u_s0 (unannotated) sampled d=1 at t=12ns!
grep -q "15.000 qs=.*01$" off.raw
# u_s2 (neg hold -2ns -> dd delayed 2ns) samples old d=1 at t=39.5ns, while u_s0 samples d=0!
grep -q "39.500 qs=.*1.0$" off.raw

# 3. --sdf-records (dumped and INCREMENT) must match --sdf
sed 's/^I W_OFF\./I W_REC./' rec.txt > rec_rel.txt
nvc --work=w_rec -a cells.sv tb.sv
nvc --work=w_rec -e --sdf-records=rec_rel.txt top
nvc --work=w_rec -r top > srec.raw 2>&1 || true
norm srec.raw > srec.txt
diff -u off.txt srec.txt

nvc --work=w_inc -a cells.sv tb.sv
nvc --work=w_inc -e --sdf-records=inc.rec top
nvc --work=w_inc -r top > inc.raw 2>&1 || true
norm inc.raw > inc.txt
diff -u off.txt inc.txt

# 4. $sdf_annotate must match --sdf (strip u_top: prefix in instance note)
nvc --work=w_call -a cells.sv tb.sv tb_call.sv
nvc --work=w_call -e top_call
nvc --work=w_call -r top_call > call.raw 2>&1 || true
sed 's/:top_call:u_top:/:top:/g' call.raw > call.fix
norm call.fix > call.txt
diff -u off.txt call.txt

# 5. --no-timing-checks disables all timing checks cleanly
nvc --work=w_notc -a cells.sv tb.sv
nvc --work=w_notc -e --no-timing-checks --sdf=ann.sdf top
nvc --work=w_notc -r top > notc.raw 2>&1 || true
! grep -q "timing check violation:" notc.raw
grep -q "FINAL vz=00000_00000_00000 vr=000_000_000 vs=0000" notc.raw
