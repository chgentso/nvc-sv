#!/bin/sh
set -xe

# Audit regression tests for svsim inout hosting, port-link transforms,
# initial for-loop bounds, and constant truth evaluation:
#   1. SB_IO inside if-generate and for-generate with external contention (X)
#   2. Non-zero-based vector range [7:4] vs [3:0] contention on same physical bit
#   3. force inside a task on an inout port
#   4. Multi-bit XOR inside V_CONCAT ({1'b1, w ^ 2'b01}) & 2-state bit pd()/pu()
#   5. initial for-loops: 8-bit wrap, unsigned >= 0, nested for with module
#      integer indices, live P == '1 $readmemh, and 4'sb1111 == 4'b1111

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >edge_mem.hex <<'EOFHEX'
a1b2
c3d4
EOFHEX

cat >svsim_inout_edge1.sv <<'EOF2'
`timescale 1ns/1ps

module edge_sb_io (
  inout PACKAGE_PIN,
  input D_OUT_0,
  input OUTPUT_ENABLE,
  output D_IN_0
);
  parameter [5:0] PIN_TYPE = 6'b011001;
  reg dout, din_0;
  always @* din_0 = PIN_TYPE[0] ? PACKAGE_PIN : 1'b0;
  always @* dout = D_OUT_0;
  assign D_IN_0 = din_0;
  generate
    if (PIN_TYPE[5:4] == 2'b01) assign PACKAGE_PIN = dout;
  endgenerate
endmodule

// 1. SB_IO inside if-generate and for-generate with external contention
module gen_wrap (
  input  [1:0] d,
  input  [1:0] ext_d,
  input  [1:0] ext_oe,
  output [1:0] q
);
  wire if_pin;
  assign if_pin = ext_oe[0] ? ext_d[0] : 1'bz;
  generate
    if (1) begin : g_if
      edge_sb_io #(.PIN_TYPE(6'b011001)) u_if (
        .PACKAGE_PIN(if_pin),
        .D_OUT_0(d[0]),
        .OUTPUT_ENABLE(1'b1),
        .D_IN_0(q[0])
      );
    end
  endgenerate

  wire [1:0] for_pin;
  assign for_pin[0] = ext_oe[1] ? ext_d[1] : 1'bz;
  genvar gi;
  generate
    for (gi = 0; gi < 1; gi = gi + 1) begin : g_for
      edge_sb_io #(.PIN_TYPE(6'b011001)) u_for (
        .PACKAGE_PIN(for_pin[gi]),
        .D_OUT_0(d[1]),
        .OUTPUT_ENABLE(1'b1),
        .D_IN_0(q[1])
      );
    end
  endgenerate
endmodule

// 2. Non-zero-based vector range [7:4] connected via child [3:0]
module vec_child (
  inout  [3:0] bus,
  input  [3:0] d,
  output [3:0] q
);
  edge_sb_io #(.PIN_TYPE(6'b011001)) u0 (
    .PACKAGE_PIN(bus[0]),
    .D_OUT_0(d[0]),
    .OUTPUT_ENABLE(1'b1),
    .D_IN_0(q[0])
  );
  assign bus[1] = 1'bz;
  assign bus[2] = 1'bz;
  assign bus[3] = 1'bz;
  assign q[3:1] = bus[3:1];
endmodule

module vec_wrap (
  input        d0,
  input        ext_d,
  input        ext_oe,
  output       q0
);
  wire [7:4] w;
  wire [3:0] q;
  // Physical LSB of w is w[4], which aliases vec_child.bus[0]
  assign w[4] = ext_oe ? ext_d : 1'bz;
  vec_child u_vc (
    .bus(w),
    .d({3'b000, d0}),
    .q(q)
  );
  assign q0 = q[0];
endmodule

// 3. force inside a task on an inout port
module task_force_pad (
  inout  pin,
  input  d,
  input  do_force,
  input  do_rel,
  output q
);
  task force_pin;
    force pin = d;
  endtask
  task rel_pin;
    release pin;
  endtask

  always @(posedge do_force) force_pin();
  always @(posedge do_rel)   rel_pin();

  reg qr;
  always @* qr = pin;
  assign q = qr;
endmodule

// 4. Multi-bit XOR inside V_CONCAT & 2-state bit pd()/pu()
module xform_sink (
  input  [2:0] cbus,
  input        bpd_in,
  input        bpu_in,
  output [2:0] cbus_q,
  output       bpd_q,
  output       bpu_q
);
  assign cbus_q = cbus;
  assign bpd_q  = bpd_in;
  assign bpu_q  = bpu_in;
endmodule

module xform_wrap (
  input        w,
  input        zsig,
  output [2:0] cbus_q,
  output       bpd_q,
  output       bpu_q
);
  function bit bit_pd(input bit x);
    bit_pd = (x === 1'bz) ? 1'b0 : x;
  endfunction
  function bit bit_pu(input bit x);
    bit_pu = (x === 1'bz) ? 1'b1 : x;
  endfunction

  xform_sink u_xs (
    .cbus({1'b1, w ^ 2'b01}),
    .bpd_in(bit_pd(zsig)),
    .bpu_in(bit_pu(zsig)),
    .cbus_q(cbus_q),
    .bpd_q(bpd_q),
    .bpu_q(bpu_q)
  );
endmodule

// 5. initial for-loop bounds + constant truth evaluation edge cases
module init_edges #(
  parameter [3:0] P_FILL = 4'b1111
) (
  input        clk,
  output [15:0] m_rm,
  output [15:0] m_nest,
  output [3:0]  eq_out,
  output [7:0]  cnt_u8,
  output [7:0]  wrap_out
);
  reg [15:0] mem_rm [0:3];
  reg [15:0] mem_nest [0:3];
  reg [3:0]  eq_r;
  reg [7:0]  cnt_r;
  reg [7:0]  wrap_r;

  integer i, j;

  // Live fill literal comparison (P_FILL == '1) -> must run $readmemh
  initial begin
    if (P_FILL == '1)
      $readmemh("edge_mem.hex", mem_rm);
    else
      mem_rm[0] = 16'hdead;
  end

  // Nested for-loop with module-scope integer indices + dead if inside loop
  initial begin
    for (i = 0; i < 2; i = i + 1) begin
      for (j = 0; j < 2; j = j + 1) begin
        if (4'sb1111 == 4'b1111)
          mem_nest[i * 2 + j] = (i * 16 + j);
        else
          mem_nest[i * 2 + j] = 16'hbad0;
      end
    end
  end

  // Signed vs unsigned equality in initial if
  initial begin
    if (4'sb1111 == 4'b1111)
      eq_r = 4'ha;
    else
      eq_r = 4'h5;
  end

  // 8-bit loop counter wrap (must NOT hang; bounded iteration in kernel)
  initial begin
    reg [7:0] k;
    reg [7:0] acc;
    acc = 8'd0;
    for (k = 8'd0; k < 8'd4; k = k + 8'd1)
      acc = acc + k;
    wrap_r = acc;
  end

  // Unsigned >= 0 comparison that stops via explicit break
  initial begin
    reg [7:0] u;
    reg [7:0] c;
    c = 8'd0;
    for (u = 8'd3; u >= 8'd0; u = u - 8'd1) begin
      c = c + 8'd1;
      if (u == 8'd0)
        break;
    end
    cnt_r = c;
  end

  reg [15:0] m_rm_q, m_nest_q;
  reg [3:0]  eq_q;
  reg [7:0]  cnt_q, wrap_q;
  always @(posedge clk) begin
    m_rm_q   <= mem_rm[0] ^ mem_rm[1];
    m_nest_q <= mem_nest[3];
    eq_q     <= eq_r;
    cnt_q    <= cnt_r;
    wrap_q   <= wrap_r;
  end
  assign m_rm     = m_rm_q;
  assign m_nest   = m_nest_q;
  assign eq_out   = eq_q;
  assign cnt_u8   = cnt_q;
  assign wrap_out = wrap_q;
endmodule

module tb;
  reg clk = 1'b0;
  always #5 clk = ~clk;

  // 1
  reg [1:0] gd = 2'b00, gext_d = 2'b00, gext_oe = 2'b00;
  wire [1:0] gq;
  gen_wrap u_gw (.d(gd), .ext_d(gext_d), .ext_oe(gext_oe), .q(gq));

  // 2
  reg vd0 = 1'b0, vext_d = 1'b0, vext_oe = 1'b0;
  wire vq0;
  vec_wrap u_vw (.d0(vd0), .ext_d(vext_d), .ext_oe(vext_oe), .q0(vq0));

  // 3
  reg tf_d = 1'b0, tf_f = 1'b0, tf_r = 1'b0, tf_drv = 1'b0;
  wire tf_pin = tf_drv;
  wire tf_q;
  task_force_pad u_tf (.pin(tf_pin), .d(tf_d), .do_force(tf_f), .do_rel(tf_r), .q(tf_q));

  // 4
  reg xw = 1'b0, xz = 1'bz;
  wire [2:0] xcbus;
  wire xbpd, xbpu;
  xform_wrap u_xf (.w(xw), .zsig(xz), .cbus_q(xcbus), .bpd_q(xbpd), .bpu_q(xbpu));

  // 5
  wire [15:0] ie_rm, ie_nest;
  wire [3:0]  ie_eq;
  wire [7:0]  ie_cnt, ie_wrap;
  init_edges u_ie (.clk(clk), .m_rm(ie_rm), .m_nest(ie_nest),
                   .eq_out(ie_eq), .cnt_u8(ie_cnt), .wrap_out(ie_wrap));

  initial begin
    #1;
    // Drive inputs cleanly after t=0 (avoids unrelated svsim t=0 watch seed gap
    // for two-level reg-init -> always @* through BIDIR kernel inout)
    gd = 2'b11; #1; gd = 2'b00;
    vd0 = 1'b1; #1; vd0 = 1'b0;
    #7;
    $display("INIT gq=%b vq0=%b tf=%b xcbus=%b bpd=%b bpu=%b rm=%h nest=%h eq=%h cnt=%d wrap=%d",
             gq, vq0, tf_q, xcbus, xbpd, xbpu, ie_rm, ie_nest, ie_eq, ie_cnt, ie_wrap);

    // Contention in generate blocks & [7:4] vs [3:0]
    gd = 2'b11; gext_oe = 2'b11; gext_d = 2'b00;
    vd0 = 1'b1; vext_oe = 1'b1;  vext_d = 1'b0;
    #10;
    $display("CONT gq=%b vq0=%b", gq, vq0);

    // Same value (1)
    gext_d = 2'b11; vext_d = 1'b1;
    #10;
    $display("SAME gq=%b vq0=%b", gq, vq0);

    // Force inside task on inout port
    tf_drv = 1'b0; tf_d = 1'b1;
    #5 tf_f = 1'b1; #5 tf_f = 1'b0;
    $display("TF_FORCE tf=%b", tf_q);
    #5 tf_r = 1'b1; #5 tf_r = 1'b0;
    $display("TF_REL tf=%b", tf_q);

    // Multi-bit XOR inside concat + 2-state bit pd/pu
    xw = 1'b1; xz = 1'bz; #5;
    $display("XF1 xcbus=%b bpd=%b bpu=%b", xcbus, xbpd, xbpu);
    xw = 1'bx; xz = 1'b1; #5;
    $display("XF2 xcbus=%b bpd=%b bpu=%b", xcbus, xbpd, xbpu);

    $display("DONE");
    $finish;
  end
endmodule
EOF2

nodebug() {
  grep -v -e '^\*\* ' -e '^   Initial procedure' -e '^SVSIM' \
    -e '^    > ' -e '^    |' -e '^ [0-9]* |' || true
}

timeout 300 nvc --work=w_off -a svsim_inout_edge1.sv -e tb
timeout 300 nvc --work=w_off --rtl-islands=off -r tb 2>&1 | nodebug > off.txt
timeout 300 nvc --work=w_fast -a svsim_inout_edge1.sv -e --sv-engine=fast tb
NVC_SVSIM_STATS=1 timeout 300 nvc --work=w_fast -r tb > fast.raw 2>&1
nodebug < fast.raw > fast.txt

diff -u off.txt fast.txt
grep -q 'EDGE_SB_IO#0.*procs=3/4.*unsupported_expr=1' fast.raw
grep -q 'CONT gq=xx vq0=x' off.txt
grep -q 'SAME gq=11 vq0=1' off.txt
grep -q 'TF_FORCE tf=1' off.txt
grep -q 'TF_REL tf=0' off.txt
grep -q 'rm=6266' off.txt
grep -q 'nest=0011' off.txt
grep -q 'eq=a' off.txt
grep -q 'cnt=  4' off.txt
grep -q 'wrap=  6' off.txt
grep -q 'DONE' off.txt
