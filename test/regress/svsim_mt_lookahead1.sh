#!/bin/sh
set -xe

# Verify SVSIM-MT Phase 2 exact per-event safe-horizon lookahead,
# dual-initializer min-cut partitioning, spin barriers, zero-message
# Phase 2 skip, RT_PD_KIND_PORT soundness (unannotated async pin and
# partial-bit vector), and dynamic post-t0 observer demotion:
# - Asymmetric cross-tile SDF delays (500 ps vs 5000 ps) with scalar wires
#   so interior lanes stay independent of observed terminal FFs and run in
#   parallel YAWNS epochs with avg_win > delta_cut and zero_msg_par > 0
# - Exact inertial pulse rejection across a cross-tile cut edge
# - Exact exit-code checking (never masking crashes with `|| true`)
# - 100% bit-exact hash and timing-check violation parity across T=1, T=2,
#   T=4, and T=4 with NVC_SVSIM_NO_WHEEL=1

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STAGE \
      NVC_NO_SVSIM_MT NVC_SVSIM_NO_WHEEL NVC_SVSIM_NO_FAST

run_check() {
  maxrc="$1"
  out="$2"
  err="$3"
  shift 3
  rc=0
  "$@" >"$out" 2>"$err" || rc=$?
  if [ "$rc" -ge 128 ]; then
    echo "FATAL: command crashed with signal rc=$rc: $*" >&2
    cat "$err" >&2 || true
    exit 1
  fi
  if [ "$rc" -gt "$maxrc" ]; then
    echo "FAIL: command exited with rc=$rc (max $maxrc): $*" >&2
    cat "$err" >&2 || true
    exit 1
  fi
}

cat >lookahead.sv <<'EOF'
`timescale 1ns/1ps

module la_cell #(
  parameter [0:0] INV = 1'b0
) (
  input  wire a,
  input  wire b,
  input  wire clk,
  output wire y,
  output wire q
);
  wire comb = INV ? ~(a ^ b) : (a ^ b);
  assign y = comb;

  reg q_reg = 1'b0;
  always @(posedge clk)
    q_reg <= comb;
  assign q = q_reg;

  specify
    (a => y) = (0.0, 0.0);
    (b => y) = (0.0, 0.0);
    (posedge clk => (q +: a)) = (0.0, 0.0);
    $setuphold(posedge clk, a, 0.0, 0.0);
  endspecify
endmodule

module la_comb #(
  parameter [0:0] INV = 1'b0
) (
  input  wire a,
  input  wire b,
  output wire y
);
  assign y = INV ? ~(a ^ b) : (a ^ b);
  specify
    (a => y) = (0.0, 0.0);
    (b => y) = (0.0, 0.0);
  endspecify
endmodule

module la_top;
  reg clk = 0;
  reg [3:0] din_fast = 4'b0;
  reg [3:0] din_slow = 4'b0;
  // Scalar wires prevent slice-link merging across lanes
  wire y0, y1, y2, y3, y4, y5, y6, y7;
  wire y8, y9, y10, y11, y12, y13, y14, y15;
  wire q0, q15;

  // Input stage buffers driving pure INTERCONNECT chains
  la_comb #(.INV(0)) i0 (.a(din_fast[0]), .b(din_fast[1]), .y(y0));
  la_comb #(.INV(1)) i1 (.a(din_fast[2]), .b(din_fast[3]), .y(y1));
  la_comb #(.INV(0)) i2 (.a(din_slow[0]), .b(din_slow[1]), .y(y2));
  la_comb #(.INV(1)) i3 (.a(din_slow[2]), .b(din_slow[3]), .y(y3));

  // Lane A (short internal 250 ps, 500 ps cut to Lane B)
  la_comb #(.INV(0)) u4 (.a(y0),  .b(y1),  .y(y4));
  la_comb #(.INV(1)) u5 (.a(y4),  .b(y0),  .y(y5));
  la_comb #(.INV(0)) u6 (.a(y5),  .b(y4),  .y(y6));

  // Lane B (long internal 1500 ps, 5000 ps cut to Lane C)
  la_comb #(.INV(1)) u7 (.a(y2),  .b(y4),  .y(y7));
  la_comb #(.INV(0)) u8 (.a(y7),  .b(y2),  .y(y8));
  la_comb #(.INV(1)) u9 (.a(y8),  .b(y7),  .y(y9));

  // Lane C (long internal 1800 ps, 5000 ps cut to Lane D)
  la_comb #(.INV(0)) u10(.a(y3),  .b(y9),  .y(y10));
  la_comb #(.INV(1)) u11(.a(y10), .b(y3),  .y(y11));
  la_comb #(.INV(0)) u12(.a(y11), .b(y10), .y(y12));

  // Lane D (long internal 2100 ps)
  la_comb #(.INV(1)) u13(.a(y12), .b(y6),  .y(y13));
  la_comb #(.INV(0)) u14(.a(y13), .b(y12), .y(y14));
  la_comb #(.INV(1)) u15(.a(y14), .b(y13), .y(y15));

  // Terminal FFs with timing checks
  la_cell #(.INV(0)) uf0 (.a(din_fast[0]), .b(y6),  .clk(clk), .y(), .q(q0));
  la_cell #(.INV(0)) uf15(.a(y15),         .b(y12), .clk(clk), .y(), .q(q15));

  integer cyc;
  reg [63:0] hash = 64'h14650fb0739d0383;

  initial begin
    #20;
    // Phase A: only slow lanes toggle (fast lane with 500 ps cut stays idle)
    for (cyc = 0; cyc < 16; cyc = cyc + 1) begin
      din_slow = (cyc * 7 + 1) & 4'hf;
      #20 clk = 1;
      #20 clk = 0;
      hash = (hash ^ {62'h0, q0, q15}) * 64'h100000001b3;
    end
    // Phase B: all lanes toggle together including cross-tile short cut
    for (cyc = 0; cyc < 16; cyc = cyc + 1) begin
      din_fast = (cyc * 3 + 5) & 4'hf;
      din_slow = (cyc * 11 + 2) & 4'hf;
      #20 clk = 1;
      #20 clk = 0;
      hash = (hash ^ {62'h0, q0, q15}) * 64'h100000001b3;
    end
    // Phase C: narrow pulse on din_fast[0] to exercise inertial rejection on 500 ps cut
    #5 din_fast[0] = ~din_fast[0];
    #0.2 din_fast[0] = ~din_fast[0];
    #14.8 clk = 1;
    #20 clk = 0;
    hash = (hash ^ {62'h0, q0, q15}) * 64'h100000001b3;
    // Deliberate setup violation near posedge clk
    #19.9 din_fast[0] = ~din_fast[0];
    #0.1 clk = 1;
    #20 clk = 0;
    hash = (hash ^ {62'h0, q0, q15}) * 64'h100000001b3;
    $display("MT_LA_HASH=%016x q0=%b q15=%b", hash, q0, q15);
    $finish;
  end
endmodule
EOF

cat >la_top.sdf <<'EOF'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "la_top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "la_top") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT i0/y u4/a (300:300:300))
      (INTERCONNECT i0/y u5/b (300:300:300))
      (INTERCONNECT i1/y u4/b (300:300:300))
      (INTERCONNECT i2/y u7/a (300:300:300))
      (INTERCONNECT i2/y u8/b (300:300:300))
      (INTERCONNECT i3/y u10/a (300:300:300))
      (INTERCONNECT i3/y u11/b (300:300:300))
      (INTERCONNECT u4/y u5/a (250:250:250))
      (INTERCONNECT u5/y u6/a (250:250:250))
      (INTERCONNECT u4/y u6/b (250:250:250))
      (INTERCONNECT u7/y u8/a (1500:1500:1500))
      (INTERCONNECT u8/y u9/a (1500:1500:1500))
      (INTERCONNECT u7/y u9/b (1500:1500:1500))
      (INTERCONNECT u10/y u11/a (1800:1800:1800))
      (INTERCONNECT u11/y u12/a (1800:1800:1800))
      (INTERCONNECT u10/y u12/b (1800:1800:1800))
      (INTERCONNECT u13/y u14/a (2100:2100:2100))
      (INTERCONNECT u14/y u15/a (2100:2100:2100))
      (INTERCONNECT u13/y u15/b (2100:2100:2100))
      (INTERCONNECT u4/y u7/b (500:500:500))
      (INTERCONNECT u9/y u10/b (5000:5000:5000))
      (INTERCONNECT u12/y u13/a (5000:5000:5000))
      (INTERCONNECT u6/y u13/b (5000:5000:5000))
      (INTERCONNECT u6/y uf0/b (1000:1000:1000))
      (INTERCONNECT u15/y uf15/a (1000:1000:1000))
      (INTERCONNECT u12/y uf15/b (1000:1000:1000))
    ))
  )
  (CELL (CELLTYPE "la_comb") (INSTANCE i0) (DELAY (ABSOLUTE (IOPATH a y (100:100:100) (100:100:100)) (IOPATH b y (100:100:100) (100:100:100)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE i1) (DELAY (ABSOLUTE (IOPATH a y (100:100:100) (100:100:100)) (IOPATH b y (100:100:100) (100:100:100)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE i2) (DELAY (ABSOLUTE (IOPATH a y (100:100:100) (100:100:100)) (IOPATH b y (100:100:100) (100:100:100)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE i3) (DELAY (ABSOLUTE (IOPATH a y (100:100:100) (100:100:100)) (IOPATH b y (100:100:100) (100:100:100)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u4) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u5) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u6) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u7) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u8) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u9) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u10) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u11) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u12) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u13) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u14) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_comb") (INSTANCE u15) (DELAY (ABSOLUTE (IOPATH a y (150:150:150) (150:150:150)) (IOPATH b y (160:160:160) (160:160:160)))))
  (CELL (CELLTYPE "la_cell") (INSTANCE uf0) (DELAY (ABSOLUTE (IOPATH (posedge clk) q (200:200:200) (200:200:200)))) (TIMINGCHECK (SETUPHOLD a (posedge clk) (400:400:400) (50:50:50))))
  (CELL (CELLTYPE "la_cell") (INSTANCE uf15) (DELAY (ABSOLUTE (IOPATH (posedge clk) q (200:200:200) (200:200:200)))) (TIMINGCHECK (SETUPHOLD a (posedge clk) (400:400:400) (50:50:50))))
)
EOF

nvc --std=2019 -a lookahead.sv
nvc -e --sv-engine=fast --sdf=la_top=la_top.sdf la_top

run_check 1 out1.txt   err1.txt   nvc --threads=1 -r la_top
run_check 1 out2.txt   err2.txt   env NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=2 -r la_top
run_check 1 out4.txt   err4.txt   env NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r la_top
run_check 1 out4nw.txt err4nw.txt env NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_NO_WHEEL=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r la_top

grep -E "SVSIM-MT: tiles=2 delta_cut=[1-9].*epochs=[1-9]" out2.txt
grep -E "SVSIM-MT: tiles=4 delta_cut=[1-9].*epochs=[1-9]" out4.txt
grep -E "SVSIM-MT-SYNC:.*zero_msg_par=[0-9]+.*avg_win=[1-9]" out4.txt
grep -E "SVSIM-MT: tiles=4 delta_cut=[1-9].*epochs=[1-9]" out4nw.txt

# Verify avg_win strictly exceeds delta_cut (proving dynamic lookahead works)
python3 -c '
import re, sys
txt = open("out4.txt").read()
m1 = re.search(r"delta_cut=([0-9]+)fs", txt)
m2 = re.search(r"avg_win=([0-9.]+)ps", txt)
m3 = re.search(r"par=([0-9]+)", txt)
assert m1 and m2 and m3, txt
dcut_ps = int(m1.group(1)) / 1000.0
avg_ps = float(m2.group(1))
par = int(m3.group(1))
assert par > 0, f"expected par > 0, got {par}: {txt}"
assert avg_ps > dcut_ps, f"expected avg_win ({avg_ps}ps) > delta_cut ({dcut_ps}ps): {txt}"
'

grep "^MT_LA_HASH=" out1.txt >h1.txt
grep "^MT_LA_HASH=" out2.txt >h2.txt
grep "^MT_LA_HASH=" out4.txt >h4.txt
grep "^MT_LA_HASH=" out4nw.txt >h4nw.txt
diff -u h1.txt h2.txt
diff -u h1.txt h4.txt
diff -u h1.txt h4nw.txt

grep -c "timing check violation" err1.txt >v1.txt
grep -c "timing check violation" err2.txt >v2.txt
grep -c "timing check violation" err4.txt >v4.txt
grep -c "timing check violation" err4nw.txt >v4nw.txt
test "$(cat v1.txt)" -ge 1
diff -u v1.txt v2.txt
diff -u v1.txt v4.txt
diff -u v1.txt v4nw.txt

# Part 2: Dynamic post-t0 observer attachment + RT_PD_KIND_PORT with
# unannotated async reset and partial-bit unrouted vector port.
cat >dyn_port.sv <<'EOF'
`timescale 1ns/1ps

module dp_clkbuf (
  input  wire in_clk,
  output wire out_clk
);
  assign out_clk = in_clk;
  specify
    (in_clk => out_clk) = (0.0, 0.0);
  endspecify
endmodule

module async_vec_cell (
  input  wire       clk,
  input  wire       arst,
  input  wire [3:0] d,
  output wire       y,
  output wire [3:0] vq
);
  reg q_reg = 1'b0;
  reg [3:0] v_reg = 4'b0;

  // arst is intentionally NOT listed in specify (tests spent = now - le < dmin)
  always @(posedge clk or posedge arst) begin
    if (arst) begin
      q_reg <= 1'b0;
      v_reg <= 4'b0;
    end else begin
      q_reg <= d[0] ^ d[1];
      v_reg <= d;
    end
  end

  assign y = q_reg;
  assign vq = v_reg;

  // Partial-bit IOPATH on vq: only vq[0] and vq[1] annotated; vq[3:2] unrouted
  specify
    (posedge clk => (y +: d[0])) = (0.0, 0.0);
    (posedge clk => (vq[0] +: d[0])) = (0.0, 0.0);
    (posedge clk => (vq[1] +: d[1])) = (0.0, 0.0);
  endspecify
endmodule

module dyn_port_top;
  reg clk = 0;
  reg arst = 0;
  reg [3:0] din = 4'b0;
  wire gclk;
  wire [7:0] y;
  wire [3:0] vq [0:7];

  dp_clkbuf u_clk(.in_clk(clk), .out_clk(gclk));

  async_vec_cell p0(.clk(gclk), .arst(arst), .d(din),                     .y(y[0]), .vq(vq[0]));
  async_vec_cell p1(.clk(gclk), .arst(arst), .d({vq[0][2:0], y[0]}),       .y(y[1]), .vq(vq[1]));
  async_vec_cell p2(.clk(gclk), .arst(arst), .d({vq[1][2:0], y[1]}),       .y(y[2]), .vq(vq[2]));
  async_vec_cell p3(.clk(gclk), .arst(arst), .d({vq[2][2:0], y[2]}),       .y(y[3]), .vq(vq[3]));
  async_vec_cell p4(.clk(gclk), .arst(arst), .d({vq[3][2:0], y[3]}),       .y(y[4]), .vq(vq[4]));
  async_vec_cell p5(.clk(gclk), .arst(arst), .d({vq[4][2:0], y[4]}),       .y(y[5]), .vq(vq[5]));
  async_vec_cell p6(.clk(gclk), .arst(arst), .d({vq[5][2:0], y[5]}),       .y(y[6]), .vq(vq[6]));
  async_vec_cell p7(.clk(gclk), .arst(arst), .d({vq[6][2:0], y[6]}),       .y(y[7]), .vq(vq[7]));

  integer dyn_hits = 0;
  integer cyc;
  reg [63:0] hash = 64'h14650fb0739d0383;

  // Attach dynamic observer well after t0 (after SVSIM-MT has started)
  initial begin
    #120;
    @(posedge p3.y);
    dyn_hits = dyn_hits + 1;
    @(negedge p3.y);
    dyn_hits = dyn_hits + 1;
  end

  initial begin
    #20;
    for (cyc = 0; cyc < 30; cyc = cyc + 1) begin
      din = (cyc * 5 + 1) & 4'hf;
      #10 clk = 1;
      // Trigger unannotated async reset mid-cycle after clk edge (spent > 0)
      if (cyc == 9 || cyc == 14) begin
        #1.5 arst = 1;
        #1.0 arst = 0;
        #7.5 clk = 0;
      end else begin
        #10 clk = 0;
      end
      hash = (hash ^ {52'h0, vq[7], y}) * 64'h100000001b3;
    end
    $display("MT_LA2_HASH=%016x dyn_hits=%0d y=%02x vq7=%01x", hash, dyn_hits, y, vq[7]);
    $finish;
  end
endmodule
EOF

{
  echo '(DELAYFILE (SDFVERSION "3.0") (DESIGN "dyn_port_top") (DIVIDER /) (TIMESCALE 1ps)'
  echo '  (CELL (CELLTYPE "dyn_port_top") (INSTANCE)'
  echo '    (DELAY (ABSOLUTE'
  i=0
  while [ "$i" -lt 8 ]; do
    echo "      (INTERCONNECT u_clk/out_clk p${i}/clk (300:300:300))"
    i=$((i + 1))
  done
  echo '      (INTERCONNECT p0/y p1/d[0] (500:500:500))'
  echo '      (INTERCONNECT p1/y p2/d[0] (600:600:600))'
  echo '      (INTERCONNECT p2/y p3/d[0] (700:700:700))'
  echo '      (INTERCONNECT p3/y p4/d[0] (800:800:800))'
  echo '      (INTERCONNECT p4/y p5/d[0] (900:900:900))'
  echo '      (INTERCONNECT p5/y p6/d[0] (1000:1000:1000))'
  echo '      (INTERCONNECT p6/y p7/d[0] (1100:1100:1100))'
  echo '    ))'
  echo '  )'
  echo '  (CELL (CELLTYPE "dp_clkbuf") (INSTANCE u_clk)'
  echo '    (DELAY (ABSOLUTE (IOPATH in_clk out_clk (100:100:100) (100:100:100))))'
  echo '  )'
  i=0
  while [ "$i" -lt 8 ]; do
    echo "  (CELL (CELLTYPE \"async_vec_cell\") (INSTANCE p${i})"
    echo '    (DELAY (ABSOLUTE'
    echo '      (IOPATH (posedge clk) y (2000:2000:2000) (2000:2000:2000))'
    echo '      (IOPATH (posedge clk) vq[0] (2000:2000:2000) (2000:2000:2000))'
    echo '      (IOPATH (posedge clk) vq[1] (2000:2000:2000) (2000:2000:2000))'
    echo '    ))'
    echo '  )'
    i=$((i + 1))
  done
  echo ')'
} > dyn_port.sdf

nvc --std=2019 -a dyn_port.sv
nvc -e --sv-engine=fast --sdf=dyn_port_top=dyn_port.sdf dyn_port_top

run_check 0 p1.txt   perr1.txt   nvc --threads=1 -r dyn_port_top
run_check 0 p2.txt   perr2.txt   env NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=2 -r dyn_port_top
run_check 0 p4.txt   perr4.txt   env NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r dyn_port_top
run_check 0 p4nw.txt perr4nw.txt env NVC_SVSIM_MT_FORCE=1 NVC_SVSIM_NO_WHEEL=1 NVC_SVSIM_MT_STATS=1 nvc --threads=4 -r dyn_port_top

grep "^MT_LA2_HASH=" p1.txt >ph1.txt
grep "^MT_LA2_HASH=" p2.txt >ph2.txt
grep "^MT_LA2_HASH=" p4.txt >ph4.txt
grep "^MT_LA2_HASH=" p4nw.txt >ph4nw.txt
grep -E "dyn_hits=2" ph1.txt
diff -u ph1.txt ph2.txt
diff -u ph1.txt ph4.txt
diff -u ph1.txt ph4nw.txt
