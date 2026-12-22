set -xe

# Verify time-0 z->x settling across all four SV engines (ref, default, fast,
# core) for:
#   (a) a specify-bearing cell fed by an uninitialized sequential UDP and an
#       uninitialized reg (svsim leaves the UDP output at z during reset pass 0);
#   (b) a multi-hop chained SDF IOPATH + INTERCONNECT DAG driven only by
#       uninitialized regs (downstream stages see upstream z before t=0 settle);
#   (c) a specify-bearing cell with a known 0/1 input at time 0, which must
#       retain its IEEE 1800-2017 30.5.3 path delay on z->x.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >design.sv <<'EOF2'
`timescale 1ns/1ps

primitive u_sff (q, c, d);
  output q;
  reg q;
  input c, d;
  table
    (01) 0 : ? : 0;
    (01) 1 : ? : 1;
    (1?) ? : ? : -;
    (?0) ? : ? : -;
    ?  (??) : ? : -;
  endtable
endprimitive

module sff_cell (output q, input c, d);
  u_sff u0 (q, c, d);
endmodule

module spec_pair (output o, input i0, i1);
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    if ((i0 ^ i1) === 1'b0 || (i0 ^ i1) === 1'b1)
      o_r = i0 & i1;
    else
      o_r = 1'bx;
  specify
    if (i1) (i0 => o) = (0.05, 0.1);
    ifnone (i0 => o) = (0.2, 0.15);
    (i1 *> o) = 0.1;
  endspecify
endmodule

module zero_gate (output o, input i0, i1);
  reg o_r;
  assign o = o_r;
  always @(i0 or i1)
    o_r = 1'b0;
endmodule

module dly_reg (output q, input c, d);
  reg q_r;
  assign #0.5 q = q_r;
  always @(posedge c)
    q_r <= d;
endmodule

module prim_buf (output wire y, input wire a);
  buf (y, a);
  specify
    (a => y) = 0;
  endspecify
endmodule

module xor_cell (output wire y, input wire a, b);
  assign y = a ^ b;
  specify
    (a => y) = 0;
    (b => y) = 0;
  endspecify
endmodule

module chain_dag (input wire x0, x1, output wire z);
  wire n1, n2, n3, n4;
  prim_buf p0 (.a(x0), .y(n1));
  xor_cell x_0 (.a(n1), .b(x1), .y(n2));
  prim_buf p1 (.a(n2), .y(n3));
  xor_cell x_1 (.a(n3), .b(n1), .y(n4));
  prim_buf p2 (.a(n4), .y(z));
endmodule

module known_cell (output o, input a, b);
  reg o_r;
  assign o = o_r;
  always @(a or b)
    if ((a ^ b) === 1'b0 || (a ^ b) === 1'b1)
      o_r = a | b;
    else
      o_r = 1'bx;
  specify
    (a => o) = 0.12;
    (b => o) = 0.30;
  endspecify
endmodule

module top;
  reg clk = 0;
  reg d;
  reg u_in;
  reg k_in = 1'b0;
  reg c0, c1;

  wire uq, sp_o, z_o, q_dly, c_out, k_out;

  sff_cell  u_udp  (.q(uq), .c(clk), .d(d));
  spec_pair u_sp   (.o(sp_o), .i0(u_in), .i1(uq));
  dly_reg   u_dly  (.q(q_dly), .c(clk), .d(sp_o));
  zero_gate u_zg   (.o(z_o), .i0(q_dly), .i1(sp_o));
  chain_dag u_dag  (.x0(c0), .x1(c1), .z(c_out));
  known_cell u_k   (.o(k_out), .a(c0), .b(k_in));

  initial begin
    $sdf_annotate("chain.sdf", u_dag);
    $monitor("t=%0t sp=%b zg=%b dag=%b k=%b", $realtime, sp_o, z_o, c_out, k_out);
    #2;
    c0 <= 1'b0;
    c1 <= 1'b0;
    d  <= 1'b1;
    u_in <= 1'b1;
    #2;
    clk = 1'b1;
    #2;
    c0 <= 1'b1;
    #2;
    $finish(0);
  end
endmodule
EOF2

cat >chain.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DIVIDER .) (TIMESCALE 1ns)
  (CELL (CELLTYPE "chain_dag") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT x0 p0.a (0.01))
      (INTERCONNECT p0.y x_0.a (0.01))
      (INTERCONNECT x1 x_0.b (0.01))
      (INTERCONNECT x_0.y p1.a (0.01))
      (INTERCONNECT p1.y x_1.a (0.01))
      (INTERCONNECT p0.y x_1.b (0.01))
      (INTERCONNECT x_1.y p2.a (0.01))
      (INTERCONNECT p2.y z (0.01))
    )))
  (CELL (CELLTYPE "prim_buf") (INSTANCE p0)
    (DELAY (ABSOLUTE (IOPATH a y (0.04) (0.06)))))
  (CELL (CELLTYPE "xor_cell") (INSTANCE x_0)
    (DELAY (ABSOLUTE (IOPATH a y (0.05)) (IOPATH b y (0.05)))))
  (CELL (CELLTYPE "prim_buf") (INSTANCE p1)
    (DELAY (ABSOLUTE (IOPATH a y (0.04) (0.06)))))
  (CELL (CELLTYPE "xor_cell") (INSTANCE x_1)
    (DELAY (ABSOLUTE (IOPATH a y (0.05)) (IOPATH b y (0.05)))))
  (CELL (CELLTYPE "prim_buf") (INSTANCE p2)
    (DELAY (ABSOLUTE (IOPATH a y (0.04) (0.06)))))
)
EOF2

run_mode() {
  local tag=$1; shift
  nvc --work="w_$tag" -a design.sv -e "$@" top
  nvc --work="w_$tag" -r top >"$tag.raw" 2>&1
  grep '^t=' "$tag.raw" >"$tag.txt"
}

run_mode ref  --rtl-islands=off
run_mode def
run_mode fast --sv-engine=fast
run_mode core --sv-engine=core

# (a) sp settles z->x at t=0 (not delayed by 100ps), so zg stays x until q_dly
#     arrives at t=500;
# (b) dag settles z->x at t=0 (not z until cumulative delay expires), and
#     post-t0 transitions reflect exact cumulative INTERCONNECT+IOPATH delays:
#       c0/c1=0 at 2000 -> p0(70)+x_0(60)+p1(70)+x_1(60)+p2(70)+z(10) = 2340
#       c0=1    at 6000 -> fast path p0(50)+x_1(60)+p2(50)+z(10) = 6170
#                          slow path p0(50)+x_0(60)+p1(50)+x_1(60)+p2(70)+z(10) = 6300
# (c) k has a known 1'b0 input at t=0 so its z->x keeps the 300ps path delay.
cat >gold.txt <<'EOF2'
t=0 sp=x zg=x dag=x k=z
t=300 sp=x zg=x dag=x k=x
t=500 sp=x zg=0 dag=x k=x
t=2120 sp=x zg=0 dag=x k=0
t=2340 sp=x zg=0 dag=0 k=0
t=4100 sp=1 zg=0 dag=0 k=0
t=6120 sp=1 zg=0 dag=0 k=1
t=6170 sp=1 zg=0 dag=1 k=1
t=6300 sp=1 zg=0 dag=0 k=1
EOF2

diff -u gold.txt ref.txt
diff -u ref.txt def.txt
diff -u ref.txt fast.txt
diff -u ref.txt core.txt
