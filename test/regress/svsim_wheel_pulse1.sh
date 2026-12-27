#!/bin/sh
set -xe

# 4096-slot timing wheel with multiple exact timestamps per bucket, inertial
# path pulses (PATHPULSE reject limit) and a delayed-update chain:
# - bit-exact output against kernel path stages and against NVC_SVSIM_NO_WHEEL=1
# - hosted NET/PATH stages active in svsim

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_NO_WHEEL

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >cells.sv <<'EOF2'
`timescale 1ns/1ps

module n_dff (input clk, input d, input en, output q);
  reg r = 1'b0;
  always @(posedge clk) if (en) r <= d;
  assign q = r;
  specify
    if (en) (posedge clk => (q : d)) = (4, 6);
    ifnone  (posedge clk => (q : d)) = (5, 7);
    specparam PATHPULSE$ = (1, 1);
  endspecify
endmodule

module n_buf (input a, output y);
  assign y = a;
  specify
    (a => y) = (6, 6);
    specparam PATHPULSE$ = (1, 1);
  endspecify
endmodule
EOF2

cat >tb.sv <<'EOF2'
`timescale 1ns/1ps

module top;
  reg clk = 0;
  reg d = 0;
  reg p = 0;

  wire q1, q2, b0, b1, b2, bq, pm, pq;

  n_dff u_ff1 (.clk(clk), .d(d), .en(1'b1), .q(q1));
  n_dff u_ff2 (.clk(clk), .d(q1), .en(1'b1), .q(q2));

  // Delays 101ps, 102ps and 103ps land in the same 8.192ps wheel bucket
  // while remaining distinct exact timestamps; the chain then feeds a FF.
  n_buf u_b0 (.a(d),  .y(b0));
  n_buf u_b1 (.a(b0), .y(b1));
  n_buf u_b2 (.a(b1), .y(b2));
  n_dff u_bq (.clk(clk), .d(b2), .en(1'b1), .q(bq));

  // Unannotated 6ns specify path with PATHPULSE reject 1ns: rapid 2ns pulses
  // create pending depth > 1 entries (overflow heap + wheel interaction).
  n_buf u_pulse (.a(p), .y(pm));
  n_dff u_pq (.clk(clk), .d(pm), .en(1'b1), .q(pq));

  always #10 clk = ~clk;

  integer cyc;
  reg [63:0] hash = 64'h84222325cbf29ce4;
  initial begin
    for (cyc = 0; cyc < 80; cyc = cyc + 1) begin
      #2;
      d = cyc[0];
      if (cyc == 12) begin
        #1 p = 1'b1;
        #2 p = 1'b0;
        #2 p = 1'b1;
        #2 p = 1'b0;
      end
      if (cyc == 30) begin
        #1 p = 1'b1;
        #2 p = 1'b0;
      end
      #3;
      hash = (hash ^ {54'h0,
                       q1 === 1'b1, q1 === 1'b0,
                       q2 === 1'b1, q2 === 1'b0,
                       bq === 1'b1, bq === 1'b0,
                       pq === 1'b1, pq === 1'b0}) * 64'h100000001b3;
    end
    $display("WHEEL_HASH=%016x q1=%b q2=%b bq=%b pq=%b",
             hash, q1, q2, bq, pq);
    $finish;
  end
endmodule
EOF2

cat >ann.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DESIGN "top")
  (DIVIDER .)
  (TIMESCALE 1ps)
  (CELL (CELLTYPE "n_buf") (INSTANCE u_b0)
    (DELAY (ABSOLUTE (IOPATH a y (101:101:101) (101:101:101)))))
  (CELL (CELLTYPE "n_buf") (INSTANCE u_b1)
    (DELAY (ABSOLUTE (IOPATH a y (102:102:102) (102:102:102)))))
  (CELL (CELLTYPE "n_buf") (INSTANCE u_b2)
    (DELAY (ABSOLUTE (IOPATH a y (103:103:103) (103:103:103)))))
)
EOF2

nvc --work=w_off --rtl-islands=off -a cells.sv tb.sv
nvc --work=w_off --rtl-islands=off -e --sdf=ann.sdf top
nvc --work=w_off --rtl-islands=off -r top 2>&1 | nodebug > off.txt

nvc --work=w_fast --sv-engine=fast -a cells.sv tb.sv
nvc --work=w_fast --sv-engine=fast -e --sdf=ann.sdf top
NVC_SVSIM_RTSTATS=1 nvc --work=w_fast --sv-engine=fast -r top > fast.raw 2> fast.err
grep -v '^SVSIM' fast.raw > fast.txt
cat fast.err >> fast.txt
NVC_SVSIM_NO_WHEEL=1 nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug > nowheel.txt

grep '^WHEEL_HASH=' off.txt > h_off.txt
grep '^WHEEL_HASH=' fast.txt > h_fast.txt
grep '^WHEEL_HASH=' nowheel.txt > h_nowheel.txt
diff -u h_off.txt h_fast.txt
diff -u h_off.txt h_nowheel.txt
grep -q '^SVSIM-RT: stages total=.*svsim=[1-9]' fast.err
grep -q '^SVSIM-RT: tx sched=[1-9]' fast.err
