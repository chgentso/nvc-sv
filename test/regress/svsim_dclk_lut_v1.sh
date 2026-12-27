#!/bin/sh
set -xe

# Derived-clock merging (svsim_build_dclk) when a root net newly gains
# SVSIM_NET_EDGES while had_edge_fwd is false: the writer LUT for that root
# net must drop SVSIM_LUT_V1_ONLY / SVSIM_LUT_INLINE_MARK so it writes the
# arena and runs svsim_edge_test() on every transition.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_DCLK NVC_SVSIM_ARM

cat >dclk_lut.sv <<'EOF2'
`timescale 1ns/1ps

module clkd (output wire cko, input wire c);
  assign cko = ~c;
endmodule

module dfx #(parameter [0:0] NEG = 1'b0) (
  input  wire c, d, rst,
  output wire q
);
  wire pclk = c ^ NEG;
  reg qr = 1'b0;
  assign #0.2 q = qr;
  always @(posedge pclk)
    if (rst)
      qr <= 1'b0;
    else
      qr <= d;
endmodule

module tb;
  reg clk = 1'b0;
  reg rst = 1'b1;
  reg d0 = 1'b0;
  reg d1 = 1'b1;
  wire dk, q0, q1;

  clkd u_inv (.cko(dk), .c(clk));
  dfx #(.NEG(1'b0)) u_f0 (.c(dk), .d(d0), .rst(rst), .q(q0));
  dfx #(.NEG(1'b1)) u_f1 (.c(dk), .d(d1), .rst(rst), .q(q1));

  always #5 clk = ~clk;

  initial begin
    #12 rst = 1'b0;
    repeat (12) begin
      @(posedge clk);
      d0 <= ~d0;
      d1 <= d0 ? 1'bx : 1'b1;
      #1;
      $display("T=%0t q0=%b q1=%b", $time, q0, q1);
    end
    $display("DONE q0=%b q1=%b", q0, q1);
    $finish;
  end
endmodule
EOF2

nodebug() {
  grep -v -e '^\*\* ' -e '^   Initial procedure' -e '^SVSIM' || true
}

nvc --work=w_off --rtl-islands=off -a dclk_lut.sv -e tb -r 2>&1 | nodebug > off.txt

nvc --work=w_fast -a dclk_lut.sv -e --sv-engine=fast tb
NVC_SVSIM_RTSTATS=1 nvc --work=w_fast -r tb > fast.raw 2> fast.err
grep -v '^SVSIM' fast.raw | nodebug > fast.txt
NVC_SVSIM_DCLK=0 nvc --work=w_fast -r tb 2>&1 | nodebug > nodclk.txt

diff -u off.txt fast.txt
diff -u off.txt nodclk.txt
grep -q 'DONE' off.txt
grep -q 'dclk=[1-9]' fast.err
