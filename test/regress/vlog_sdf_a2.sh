set -xe

# SDF lane A2: PORT, INTERCONNECT (driver resolution, non-matching source
# ignored, multi-bit concat driver), NETDELAY on instance input port,
# INCREMENT clamped at 0, inertial pulse rejection (reject = delay),
# separate -e/-r persistence, --sdf-records, and 3-engine parity.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >cells.sv <<'EOF2'
`timescale 1ns/1ps

module s_plain (output y, input a);
  assign y = a;
endmodule

module s_buf (output y, input a);
  assign y = a;
  specify
    (a => y) = (2, 3);
  endspecify
endmodule

module s_vec2 (output [1:0] y, input a);
  assign y = {a, ~a};
endmodule

module s_invec (output [1:0] y, input [1:0] a);
  assign y = a;
endmodule
EOF2

cat >tb.sv <<'EOF2'
`timescale 1ns/1ps

module top;
  reg a = 0, b = 0;
  wire w_drv, w_other, w_hi, w_lo;
  wire yp0, yp1, yp2, yic_ok, yic_no, yic_vec, ynd, yinc, yrej;
  wire [1:0] ycat;

  // Drivers for INTERCONNECT tests
  s_plain u_drv   (.y(w_drv),   .a(a));
  s_plain u_other (.y(w_other), .a(b));
  s_vec2  u_vec   (.y({w_hi, w_lo}), .a(a));

  // PORT on shared-body instances (unannotated, fast, slow)
  s_plain u_p0 (.y(yp0), .a(w_drv));
  s_plain u_p1 (.y(yp1), .a(w_drv));
  s_plain u_p2 (.y(yp2), .a(w_drv));

  // INTERCONNECT: matching source vs non-matching source vs concat bit source
  s_buf   u_ic_ok  (.y(yic_ok),  .a(w_drv));
  s_buf   u_ic_no  (.y(yic_no),  .a(w_drv));
  s_plain u_ic_vec (.y(yic_vec), .a(w_hi));

  // NETDELAY on instance input port
  s_plain u_nd (.y(ynd), .a(w_drv));

  // INCREMENT + clamp at 0
  s_plain u_inc (.y(yinc), .a(w_drv));

  // Inertial pulse rejection (reject = delay = 10ns)
  s_plain u_rej (.y(yrej), .a(w_drv));

  // PORT on multi-bit input port connected to a concatenation actual
  s_invec u_cat (.y(ycat), .a({1'b0, w_drv}));

  always @(yp0)     $display("%0t yp0=%b",     $time, yp0);
  always @(yp1)     $display("%0t yp1=%b",     $time, yp1);
  always @(yp2)     $display("%0t yp2=%b",     $time, yp2);
  always @(yic_ok)  $display("%0t yic_ok=%b",  $time, yic_ok);
  always @(yic_no)  $display("%0t yic_no=%b",  $time, yic_no);
  always @(yic_vec) $display("%0t yic_vec=%b", $time, yic_vec);
  always @(ynd)     $display("%0t ynd=%b",     $time, ynd);
  always @(yinc)    $display("%0t yinc=%b",    $time, yinc);
  always @(yrej)    $display("%0t yrej=%b",    $time, yrej);
  always @(ycat[0]) $display("%0t ycat0=%b",   $time, ycat[0]);

  initial begin
    // Step 1: rising edge at 100ns
    #100 a = 1;
    // Step 2: falling edge at 200ns
    #100 a = 0;
    // Step 3: 6ns pulse at 300ns..306ns -> rejected by u_rej (delay=10ns)
    #100 a = 1;
    #6   a = 0;
    // Step 4: 12ns pulse at 400ns..412ns -> passed by u_rej (delay=10ns)
    #94  a = 1;
    #12  a = 0;
    #100 $finish;
  end
endmodule
EOF2

cat >ann.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DIVIDER /)
  (TIMESCALE 1ns)
  (CELL (CELLTYPE "s_plain") (INSTANCE u_p1)
    (DELAY (ABSOLUTE (PORT a (4) (6)))))
  (CELL (CELLTYPE "s_plain") (INSTANCE u_p2)
    (DELAY (ABSOLUTE (PORT a (9) (3)))))
  (CELL (CELLTYPE "top") (INSTANCE )
    (DELAY (ABSOLUTE
      (INTERCONNECT u_drv/y u_ic_ok/a (5) (7))
      (INTERCONNECT u_other/y u_ic_no/a (12) (12))
      (INTERCONNECT u_vec/y[1] u_ic_vec/a (8) (4))
      (NETDELAY u_nd/a (6) (4)))))
  (CELL (CELLTYPE "s_plain") (INSTANCE u_inc)
    (DELAY (ABSOLUTE (PORT a (5))))
    (DELAY (INCREMENT (PORT a (-8) (4)))))
  (CELL (CELLTYPE "s_plain") (INSTANCE u_rej)
    (DELAY (ABSOLUTE (PORT a (10)))))
  (CELL (CELLTYPE "s_invec") (INSTANCE u_cat)
    (DELAY (ABSOLUTE (PORT a (7) (5)))))
)
EOF2

nvc -a cells.sv tb.sv

# 1. Separate -e then -r across all 3 engines (verifies elab persistence)
nvc --rtl-islands=off -e --sdf=ann.sdf top
nvc --rtl-islands=off -r top >ref.txt

nvc -e --sdf=ann.sdf top
nvc -r top >def.txt

nvc --sv-engine=fast -e --sdf=ann.sdf top
nvc --sv-engine=fast -r top >fast.txt

diff -u ref.txt def.txt
diff -u ref.txt fast.txt

# Check key timestamps (100000 ps = 100 ns)
# u_p0 (unannotated): 100ns rise, 200ns fall
grep -qx '100000 yp0=1' ref.txt
grep -qx '200000 yp0=0' ref.txt
# u_p1 (PORT 4ns rise, 6ns fall): 104ns, 206ns
grep -qx '104000 yp1=1' ref.txt
grep -qx '206000 yp1=0' ref.txt
# u_p2 (PORT 9ns rise, 3ns fall): 109ns, 203ns
grep -qx '109000 yp2=1' ref.txt
grep -qx '203000 yp2=0' ref.txt
# u_ic_ok (INTERCONNECT 5/7 + s_buf IOPATH 2/3): 107ns rise, 210ns fall
grep -qx '107000 yic_ok=1' ref.txt
grep -qx '210000 yic_ok=0' ref.txt
# u_ic_no (non-matching INTERCONNECT ignored, only s_buf IOPATH 2/3): 102ns, 203ns
grep -qx '102000 yic_no=1' ref.txt
grep -qx '203000 yic_no=0' ref.txt
# u_ic_vec (concat driver bit[1] INTERCONNECT 8/4): 108ns, 204ns
grep -qx '108000 yic_vec=1' ref.txt
grep -qx '204000 yic_vec=0' ref.txt
# u_nd (NETDELAY 6/4): 106ns, 204ns
grep -qx '106000 ynd=1' ref.txt
grep -qx '204000 ynd=0' ref.txt
# u_inc (ABSOLUTE 5 + INCREMENT (-8, +4) -> 0 rise, 9 fall): 100ns, 209ns
grep -qx '100000 yinc=1' ref.txt
grep -qx '209000 yinc=0' ref.txt
# u_rej (PORT 10ns, inertial reject = 10ns):
#   6ns pulse at 300ns..306ns must be rejected (no 310000 yrej=1)
if grep -qx '310000 yrej=1' ref.txt; then
  echo "ERROR: u_rej did not reject 6ns pulse" >&2
  exit 1
fi
#   12ns pulse at 400ns..412ns must pass (410000 yrej=1, 422000 yrej=0)
grep -qx '410000 yrej=1' ref.txt
grep -qx '422000 yrej=0' ref.txt
# u_cat (PORT 7/5 on concat actual {1'b0, w_drv}): 107ns rise, 205ns fall
grep -qx '107000 ycat0=1' ref.txt
grep -qx '205000 ycat0=0' ref.txt

# 2. --sdf-records round-trip
nvc -e --sdf=ann.sdf --dump-sdf-records top >ann.rec
nvc -e --sdf-records=ann.rec top
nvc -r top >rec.txt
diff -u ref.txt rec.txt
