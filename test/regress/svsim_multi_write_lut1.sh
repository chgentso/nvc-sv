#!/bin/sh
set -xe

# P0-3 regression: multi-write always_comb cone where the secondary output is
# only consumed via a forwarding copy (SVSIM_NET_FWD) or clock edge
# (SVSIM_NET_EDGES) must not be collapsed into a single-output 1-bit LUT.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >mwlut.sv <<'EOF2'
`timescale 1ns/1ps

module cell2 (input wire a, input wire b, output wire O1, output wire O2,
              output wire Q);
  logic r1, r2;
  always_comb begin
    r1 = a & b;
    r2 = a ^ b;
  end
  assign O1 = ~r1;
  assign O2 = r2;

  reg qr = 1'b0;
  always @(posedge r2)
    qr <= ~qr;
  assign Q = qr;
endmodule

module top;
  reg a = 1'b0, b = 1'b0;
  wire o1, o2, q;
  cell2 u0 (.a(a), .b(b), .O1(o1), .O2(o2), .Q(q));

  integer i;
  reg [63:0] hash = 64'hcbf29ce484222325;
  initial begin
    for (i = 0; i < 32; i = i + 1) begin
      #5 {a, b} = i[1:0];
      #5;
      hash = (hash ^ {61'h0, o1, o2, q}) * 64'h100000001b3;
    end
    $display("MWLUT_HASH=%016x o1=%b o2=%b q=%b", hash, o1, o2, q);
    $finish;
  end
endmodule
EOF2

nvc --work=w_off --rtl-islands=off -a mwlut.sv
nvc --work=w_off --rtl-islands=off -e top
nvc --work=w_off --rtl-islands=off -r top 2>&1 | nodebug > off.txt

nvc --work=w_fast --sv-engine=fast -a mwlut.sv
nvc --work=w_fast --sv-engine=fast -e top
nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug > fast1.txt
nvc --work=w_fast --sv-engine=fast -r --threads=4 top 2>&1 | nodebug > fast4.txt

grep '^MWLUT_HASH=' off.txt > h_off.txt
grep '^MWLUT_HASH=' fast1.txt > h_fast1.txt
grep '^MWLUT_HASH=' fast4.txt > h_fast4.txt
diff -u h_off.txt h_fast1.txt
diff -u h_off.txt h_fast4.txt
