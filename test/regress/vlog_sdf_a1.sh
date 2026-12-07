set -xe

# SDF lane A1: per-instance value slices for IOPATH, COND/CONDELSE, DEVICE,
# PATHPULSE/PATHPULSEPERCENT, INCREMENT, bit-selects, all-zero specify paths
# activated by SDF, separate -e/-r persistence, --sdf / --sdf-records /
# $sdf_annotate, and parity across all three SV engines.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >cells.sv <<'EOF2'
`timescale 1ns/1ps

module s_buf (output y, input a);
  assign y = a;
  specify
    (a => y) = (2, 3);
  endspecify
endmodule

module s_zero (output y, input a);
  assign y = a;
  specify
    (a => y) = 0;
  endspecify
endmodule

module s_cond (output y, input a, s);
  assign y = a ^ s;
  specify
    if (s) (a => y) = 1;
    ifnone (a => y) = 1;
    (s => y) = 1;
  endspecify
endmodule

module s_vec (output [1:0] y, input a);
  assign y = {a, ~a};
  specify
    (a *> y) = 2;
  endspecify
endmodule
EOF2

cat >tb.sv <<'EOF2'
`timescale 1ns/1ps

module top;
  reg a = 0, s = 0;
  wire y0, y1, y2, yz, yc1, yc2, yd, yp, ypp, yi;
  wire [1:0] yv;

  // Three instances of s_buf: unannotated, fast, slow
  s_buf  u0   (.y(y0),  .a(a));
  s_buf  u1   (.y(y1),  .a(a));
  s_buf  u2   (.y(y2),  .a(a));
  // All-zero specify body activated by SDF
  s_zero uz   (.y(yz),  .a(a));
  // COND + CONDELSE vs unconditional IOPATH on conditional cell
  s_cond uc1  (.y(yc1), .a(a), .s(s));
  s_cond uc2  (.y(yc2), .a(a), .s(s));
  // DEVICE, PATHPULSE, PATHPULSEPERCENT, INCREMENT
  s_buf  ud   (.y(yd),  .a(a));
  s_buf  up   (.y(yp),  .a(a));
  s_buf  upp  (.y(ypp), .a(a));
  s_buf  ui   (.y(yi),  .a(a));
  // Vector bit-select IOPATH
  s_vec  uv   (.y(yv),  .a(a));

  always @(y0)    $display("%0t y0=%b",  $time, y0);
  always @(y1)    $display("%0t y1=%b",  $time, y1);
  always @(y2)    $display("%0t y2=%b",  $time, y2);
  always @(yz)    $display("%0t yz=%b",  $time, yz);
  always @(yc1)   $display("%0t yc1=%b", $time, yc1);
  always @(yc2)   $display("%0t yc2=%b", $time, yc2);
  always @(yd)    $display("%0t yd=%b",  $time, yd);
  always @(yp)    $display("%0t yp=%b",  $time, yp);
  always @(ypp)   $display("%0t ypp=%b", $time, ypp);
  always @(yi)    $display("%0t yi=%b",  $time, yi);
  always @(yv[1]) $display("%0t yv1=%b", $time, yv[1]);
  always @(yv[0]) $display("%0t yv0=%b", $time, yv[0]);

  initial begin
    // Step 1: rising edge on a (s=0 -> ifnone active)
    #100 a = 1;
    // Step 2: falling edge on a (s=0)
    #100 a = 0;
    // Step 3: switch s=1, then rising edge on a (COND s active)
    #100 s = 1;
    #100 a = 1;
    #100 a = 0;
    // Step 4: short 3ns pulse on a:
    //   up  has delay=10, reject=4 -> 3ns pulse REJECTED
    //   upp has delay=10, percent=20 (reject=2) -> 3ns pulse PASSED
    #100 a = 1;
    #3   a = 0;
    #100 $finish;
  end
endmodule
EOF2

cat >ann.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DIVIDER /)
  (TIMESCALE 1ns)
  (CELL (CELLTYPE "s_buf") (INSTANCE u1)
    (DELAY (ABSOLUTE (IOPATH a y (4) (5)))))
  (CELL (CELLTYPE "s_buf") (INSTANCE u2)
    (DELAY (ABSOLUTE (IOPATH a y (8) (9)))))
  (CELL (CELLTYPE "s_zero") (INSTANCE uz)
    (DELAY (ABSOLUTE (IOPATH a y (6)))))
  (CELL (CELLTYPE "s_cond") (INSTANCE uc1)
    (DELAY (ABSOLUTE
      (COND s (IOPATH a y (7)))
      (CONDELSE (IOPATH a y (3)))
      (IOPATH s y (2)))))
  (CELL (CELLTYPE "s_cond") (INSTANCE uc2)
    (DELAY (ABSOLUTE
      (IOPATH a y (5))
      (IOPATH s y (2)))))
  (CELL (CELLTYPE "s_buf") (INSTANCE ud)
    (DELAY (ABSOLUTE (DEVICE y (11)))))
  (CELL (CELLTYPE "s_buf") (INSTANCE up)
    (DELAY
      (ABSOLUTE (IOPATH a y (10)))
      (PATHPULSE a y (4) (4))))
  (CELL (CELLTYPE "s_buf") (INSTANCE upp)
    (DELAY
      (ABSOLUTE (IOPATH a y (10)))
      (PATHPULSEPERCENT a y (20))))
  (CELL (CELLTYPE "s_buf") (INSTANCE ui)
    (DELAY
      (ABSOLUTE (IOPATH a y (5)))
      (INCREMENT (IOPATH a y (-10) (4)))))
  (CELL (CELLTYPE "s_vec") (INSTANCE uv)
    (DELAY (ABSOLUTE
      (IOPATH a y[1] (7))
      (IOPATH a y[0] (3)))))
)
EOF2

# 1. Separate -e then -r with --sdf across all three engines
nvc -a cells.sv tb.sv

nvc --rtl-islands=off -e --sdf=ann.sdf top
nvc --rtl-islands=off -r top >ref.txt

nvc -e --sdf=ann.sdf top
nvc -r --stats top >def.raw 2>def.err
grep -q 'elab_mir:yes' def.err
grep -v '^SVSIM-AUTO:' def.raw >def.txt

nvc --sv-engine=fast -e --sdf=ann.sdf top
nvc --sv-engine=fast -r --stats top >fast.raw 2>fast.err
grep -q 'elab_mir:yes' fast.err
grep -v '^SVSIM-AUTO:' fast.raw >fast.txt

diff -u ref.txt def.txt
diff -u ref.txt fast.txt

# Check key timestamps in ref.txt (100000 ps = 100 ns)
# u0 (default 2ns rise, 3ns fall): 102ns y0=1, 203ns y0=0
grep -qx '102000 y0=1' ref.txt
grep -qx '203000 y0=0' ref.txt
# u1 (4ns rise, 5ns fall): 104ns y1=1, 205ns y1=0
grep -qx '104000 y1=1' ref.txt
grep -qx '205000 y1=0' ref.txt
# u2 (8ns rise, 9ns fall): 108ns y2=1, 209ns y2=0
grep -qx '108000 y2=1' ref.txt
grep -qx '209000 y2=0' ref.txt
# uz (all-zero specify body annotated to 6ns): 106ns yz=1, 206ns yz=0
grep -qx '106000 yz=1' ref.txt
grep -qx '206000 yz=0' ref.txt
# uc1 (ifnone=3ns at 100ns, COND s=7ns at 400ns)
grep -qx '103000 yc1=1' ref.txt
grep -qx '407000 yc1=0' ref.txt
# uc2 (unconditional IOPATH=5ns annotates both ifnone and COND)
grep -qx '105000 yc2=1' ref.txt
grep -qx '405000 yc2=0' ref.txt
# ud (DEVICE 11ns)
grep -qx '111000 yd=1' ref.txt
# ui (ABSOLUTE 5ns + INCREMENT (-10, +4) -> rise clamped to 0, fall = 9ns)
grep -qx '100000 yi=1' ref.txt
grep -qx '209000 yi=0' ref.txt
# uv (bit select: y[1]=7ns, y[0]=3ns)
grep -qx '107000 yv1=1' ref.txt
grep -qx '103000 yv0=0' ref.txt
# Pulse at 600ns..603ns (3ns pulse):
#   up  (reject=4ns): 3ns pulse must be rejected (no 610000 yp=1)
if grep -qx '610000 yp=1' ref.txt; then
  echo "ERROR: up did not reject 3ns pulse" >&2
  exit 1
fi
#   upp (percent=20% of 10ns = 2ns reject): 3ns pulse must pass (610000 ypp=1, 613000 ypp=0)
grep -qx '610000 ypp=1' ref.txt
grep -qx '613000 ypp=0' ref.txt

# 2. --sdf-records path (dump records from --sdf, then re-elaborate from records)
nvc -e --sdf=ann.sdf --dump-sdf-records top >ann.rec
nvc -e --sdf-records=ann.rec top
nvc -r top >rec.txt
diff -u ref.txt rec.txt

# 3. $sdf_annotate path
cat >tb_call.sv <<'EOF2'
`timescale 1ns/1ps
module top_call;
  reg a = 0;
  wire y1, yz;
  s_buf  u1 (.y(y1), .a(a));
  s_zero uz (.y(yz), .a(a));
  always @(y1) $display("%0t y1=%b", $time, y1);
  always @(yz) $display("%0t yz=%b", $time, yz);
  initial begin
    $sdf_annotate("call.sdf");
    #100 a = 1;
    #100 a = 0;
    #50 $finish;
  end
endmodule
EOF2

cat >call.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DIVIDER /)
  (TIMESCALE 1ns)
  (CELL (CELLTYPE "s_buf") (INSTANCE u1)
    (DELAY (ABSOLUTE (IOPATH a y (7)))))
  (CELL (CELLTYPE "s_zero") (INSTANCE uz)
    (DELAY (ABSOLUTE (IOPATH a y (9)))))
)
EOF2

nvc -a cells.sv tb_call.sv
nvc -e top_call
nvc -r top_call >call_def.txt
nvc --rtl-islands=off -e top_call
nvc --rtl-islands=off -r top_call >call_ref.txt
nvc --sv-engine=fast -e top_call
nvc --sv-engine=fast -r top_call >call_fast.txt
diff -u call_ref.txt call_def.txt
diff -u call_ref.txt call_fast.txt
grep -qx '107000 y1=1' call_ref.txt
grep -qx '109000 yz=1' call_ref.txt
