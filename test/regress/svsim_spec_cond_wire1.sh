#!/bin/sh
set -xe

# P0-1 regression: internal cone-driven wires referenced inside specify
# conditional module paths and timing-check conditions must retain kernel
# signals without crashing MIR lowering/linking.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >spec_cond.sv <<'EOF2'
`timescale 1ns/1ps

module dff_cond (input wire clk, input wire d, input wire en,
                 input wire rst_n, output wire q);
  wire cond = en & rst_n;
  wire d_int = d & en;
  reg r = 1'b0;
  always @(posedge clk or negedge rst_n) begin
    if (!rst_n)
      r <= 1'b0;
    else if (en)
      r <= d;
  end
  assign q = r;

  specify
    if (cond) (posedge clk => (q : d)) = (4, 6);
    $setuphold(posedge clk &&& (cond == 1'b1), posedge d_int, 2, 1);
  endspecify
endmodule

module top;
  reg clk = 1'b0;
  reg d = 1'b0;
  reg en = 1'b0;
  reg rst_n = 1'b0;
  wire q;

  dff_cond u0 (.clk(clk), .d(d), .en(en), .rst_n(rst_n), .q(q));

  always #10 clk = ~clk;

  integer cyc;
  reg [63:0] hash = 64'hcbf29ce484222325;
  initial begin
    #2 rst_n = 1'b1;
    en = 1'b1;
    for (cyc = 0; cyc < 20; cyc = cyc + 1) begin
      #3 d = cyc[0];
      #5;
      hash = (hash ^ {62'h0, q === 1'b1, q === 1'b0}) * 64'h100000001b3;
      #2;
    end
    $display("SPEC_COND_HASH=%016x q=%b", hash, q);
    $finish;
  end
endmodule
EOF2

nvc --work=w_off --rtl-islands=off -a spec_cond.sv
nvc --work=w_off --rtl-islands=off -e top
nvc --work=w_off --rtl-islands=off -r top 2>&1 | nodebug > off.txt

nvc --work=w_fast --sv-engine=fast -a spec_cond.sv
nvc --work=w_fast --sv-engine=fast -e top
nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug > fast1.txt
nvc --work=w_fast --sv-engine=fast -r --threads=4 top 2>&1 | nodebug > fast4.txt

grep '^SPEC_COND_HASH=' off.txt > h_off.txt
grep '^SPEC_COND_HASH=' fast1.txt > h_fast1.txt
grep '^SPEC_COND_HASH=' fast4.txt > h_fast4.txt
diff -u h_off.txt h_fast1.txt
diff -u h_off.txt h_fast4.txt
