#!/bin/sh
set -xe

# P0-4 regression: rt_svsim_run_until must run postponed $strobe/$monitor and
# non-hosted timing checks (with notifier) at the exact timestamp t_sv when an
# internal SDF delay chain wakes them after rt_svsim_commit.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_NO_FAST

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    -e '^SVSIM' || true
}

cat >fastreg.sv <<'EOF2'
`timescale 1ns/1ps

module n_buf (input wire a, output wire y);
  assign y = a;
  specify
    (a => y) = (3, 3);
  endspecify
endmodule

module n_dff (input wire clk, input wire d, output wire q);
  reg r = 1'b0;
  always @(posedge clk) r <= d;
  assign q = r;
  specify
    (posedge clk => (q : d)) = (2, 2);
  endspecify
endmodule

module chk_cell (input wire clk, input wire d, output wire y);
  reg ntf = 1'b0;
  assign y = ntf;
  specify
    $setuphold(posedge clk, posedge d, 4, 4, ntf);
  endspecify
endmodule

module top;
  reg clk_in = 1'b0;
  reg d_in = 1'b0;
  wire c1, c2, c3, q, ntf_out;

  // Pure internal SDF buffer chain before FF and timing check
  n_buf u_c1 (.a(clk_in), .y(c1));
  n_buf u_c2 (.a(c1), .y(c2));
  n_buf u_c3 (.a(c2), .y(c3));
  n_dff u_ff (.clk(c3), .d(d_in), .q(q));
  chk_cell u_chk (.clk(c3), .d(q), .y(ntf_out));

  always @(q or ntf_out)
    $strobe("STR t=%0t q=%b ntf=%b", $time, q, ntf_out);

  initial begin
    #10 d_in = 1'b1;
    #2  clk_in = 1'b1;
    #20 clk_in = 1'b0;
    #10 d_in = 1'b0;
    #2  clk_in = 1'b1;
    #20 clk_in = 1'b0;
    #30;
    $display("FINAL t=%0t q=%b ntf=%b", $time, q, ntf_out);
    $finish;
  end
endmodule
EOF2

nvc --work=w_off --rtl-islands=off -a fastreg.sv
nvc --work=w_off --rtl-islands=off -e top
nvc --work=w_off --rtl-islands=off -r top 2>&1 | nodebug | grep -E '^(STR|FINAL) ' > h_off.txt

nvc --work=w_fast --sv-engine=fast -a fastreg.sv
nvc --work=w_fast --sv-engine=fast -e top
nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug | grep -E '^(STR|FINAL) ' > h_fast1.txt
NVC_SVSIM_NO_FAST=1 nvc --work=w_fast --sv-engine=fast -r top 2>&1 | nodebug | grep -E '^(STR|FINAL) ' > h_nofast.txt
nvc --work=w_fast --sv-engine=fast -r --threads=4 top 2>&1 | nodebug | grep -E '^(STR|FINAL) ' > h_fast4.txt

diff -u h_nofast.txt h_fast1.txt
diff -u h_nofast.txt h_fast4.txt
