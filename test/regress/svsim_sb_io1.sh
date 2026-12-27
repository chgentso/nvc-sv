#!/bin/sh
set -xe

# SB_IO pad hosting inside svsim:
#   - input-only pad (PIN_TYPE=6'b000001): read-only inout hosted as input
#   - output-only pad (PIN_TYPE=6'b011001): sole-driver inout hosted as output
#   - bidirectional pad (PIN_TYPE=6'b101001) shared with external driver:
#     MUST stay in kernel with full 4-state wire resolution (0/1/Z/X contention)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >sb_io1.sv <<'EOF2'
`timescale 1ns/1ps

module mini_sb_io (
  inout PACKAGE_PIN,
  input D_OUT_0,
  input OUTPUT_ENABLE,
  output D_IN_0
);
  parameter [5:0] PIN_TYPE = 6'b000000;

  reg dout, din_0;
  always @* begin
    din_0 = PIN_TYPE[0] ? PACKAGE_PIN : 1'b0;
  end
  always @* begin
    dout = D_OUT_0;
  end
  assign D_IN_0 = din_0;

  generate
    if (PIN_TYPE[5:4] == 2'b01) assign PACKAGE_PIN = dout;
    if (PIN_TYPE[5:4] == 2'b10) assign PACKAGE_PIN = OUTPUT_ENABLE ? dout : 1'bz;
  endgenerate

  specify
    (PACKAGE_PIN => D_IN_0) = (0:0:0, 0:0:0);
    (D_OUT_0 => PACKAGE_PIN) = (0:0:0, 0:0:0);
    (OUTPUT_ENABLE => PACKAGE_PIN) = (0:0:0, 0:0:0);
  endspecify
endmodule

module pad_dut (
  inout  in_pin,
  output out_pin,
  inout  bidir_pin,
  input  out_d,
  output in_q,
  input  bidir_d,
  input  bidir_oe,
  output bidir_q
);
  mini_sb_io #(.PIN_TYPE(6'b000001)) u_in (
    .PACKAGE_PIN(in_pin),
    .D_OUT_0(1'b0),
    .OUTPUT_ENABLE(1'b0),
    .D_IN_0(in_q)
  );

  mini_sb_io #(.PIN_TYPE(6'b011001)) u_out (
    .PACKAGE_PIN(out_pin),
    .D_OUT_0(out_d),
    .OUTPUT_ENABLE(1'b1),
    .D_IN_0()
  );

  mini_sb_io #(.PIN_TYPE(6'b101001)) u_bidir (
    .PACKAGE_PIN(bidir_pin),
    .D_OUT_0(bidir_d),
    .OUTPUT_ENABLE(bidir_oe),
    .D_IN_0(bidir_q)
  );
endmodule

module tb;
  reg in_drv = 1'b0;
  reg out_d = 1'b0;
  reg bidir_d = 1'b0, bidir_oe = 1'b0;
  reg tb_d = 1'b0, tb_oe = 1'b0;

  wire in_pin = in_drv;
  wire out_pin;
  wire bidir_pin = tb_oe ? tb_d : 1'bz;
  wire in_q, bidir_q;

  pad_dut dut (
    .in_pin(in_pin),
    .out_pin(out_pin),
    .bidir_pin(bidir_pin),
    .out_d(out_d),
    .in_q(in_q),
    .bidir_d(bidir_d),
    .bidir_oe(bidir_oe),
    .bidir_q(bidir_q)
  );

  task automatic check(input [8*10-1:0] tag);
    begin
      #5;
      $display("%0s in_q=%b out_pin=%b bidir_pin=%b bidir_q=%b",
               tag, in_q, out_pin, bidir_pin, bidir_q);
    end
  endtask

  initial begin
    check("INIT");

    // Input-only and output-only pads
    in_drv = 1'b1; out_d = 1'b1; check("IO1");
    in_drv = 1'b0; out_d = 1'b0; check("IO0");
    in_drv = 1'bx; out_d = 1'bz; check("IOXZ");

    // Bidirectional tristate turn-around
    bidir_oe = 1'b1; bidir_d = 1'b1; tb_oe = 1'b0; check("DUT1");
    bidir_oe = 1'b1; bidir_d = 1'b0; tb_oe = 1'b0; check("DUT0");
    bidir_oe = 1'b0; tb_oe = 1'b0;                 check("BOTH_Z");
    bidir_oe = 1'b0; tb_oe = 1'b1; tb_d = 1'b1;    check("TB1");
    bidir_oe = 1'b0; tb_oe = 1'b1; tb_d = 1'b0;    check("TB0");

    // Same-value multi-driver and active 0/1 contention -> X
    bidir_oe = 1'b1; bidir_d = 1'b1; tb_oe = 1'b1; tb_d = 1'b1; check("SAME1");
    bidir_oe = 1'b1; bidir_d = 1'b0; tb_oe = 1'b1; tb_d = 1'b1; check("CONT01");
    bidir_oe = 1'b1; bidir_d = 1'b1; tb_oe = 1'b1; tb_d = 1'b0; check("CONT10");
    bidir_oe = 1'b0; tb_oe = 1'b0;                              check("REL_Z");

    $display("DONE");
    $finish;
  end
endmodule
EOF2

nodebug() {
  grep -v -e '^\*\* ' -e '^   Initial procedure' -e '^SVSIM' \
    -e '^    > ' -e '^    |' -e '^ [0-9]* |' || true
}

nvc --work=w_off --rtl-islands=off -a sb_io1.sv -e tb -r 2>&1 | nodebug > off.txt

nvc --work=w_fast -a sb_io1.sv -e --sv-engine=fast tb
NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=w_fast -r tb > fast.raw 2> fast.err
grep -v '^SVSIM' fast.raw | nodebug > fast.txt

diff -u off.txt fast.txt
grep -q 'DONE' off.txt
grep -q 'BOTH_Z.*bidir_pin=z bidir_q=z' off.txt
grep -q 'CONT01.*bidir_pin=x bidir_q=x' off.txt
grep -q 'CONT10.*bidir_pin=x bidir_q=x' off.txt
grep -q 'MINI_SB_IO#0.*procs=3/3' fast.raw
grep -q 'MINI_SB_IO#1.*procs=4/4' fast.raw
grep -q 'MINI_SB_IO#2.*procs=3/4.*unsupported_expr=1' fast.raw
