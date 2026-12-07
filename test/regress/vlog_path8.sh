set -xe

# A module whose output port with module path delays is connected to a
# concatenation (IEEE 1800-2017 30.4): nets, part-selects, bit-selects and
# a nested concatenation.  The delay applies to the bits of the port and
# the delayed value reaches the bits of each element.  Edge and state
# dependent paths, a pulse limit and the delay selection are kept.  The
# kernel, the islands and the fast engine give the same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path8.v <<'EOF2'
`timescale 1ns/1ps

module p_two (output [1:0] y, input [1:0] a);
  assign y = a;
  specify
    (a[0] => y[0]) = (2, 3);
    (a[1] => y[1]) = (4, 5);
  endspecify
endmodule

module p_cond (output [2:0] y, input a0, a1, input en);
  assign y = {a1, a1, a0};
  specify
    if (en) (a0 *> y[0]) = (1, 2);
    ifnone (a0 *> y[0]) = (6, 7);
    (posedge a1 => (y[1] +: a1)) = (3, 4);
    (a1 => y[2]) = (2:5:8);
    specparam PATHPULSE$a1$y = (2, 2);
  endspecify
endmodule

module path8;
  reg [1:0] a = 0;
  reg en = 0;
  wire w0, w1, w2;
  wire [3:0] v;
  wire [2:0] u;
  wire [1:0] t;

  // nets, a part-select and a bit-select of vectors in one concatenation
  p_two u1 (.y({w0, v[1]}), .a(a));
  // nested concatenation
  p_two u2 (.y({{w1}, {v[0]}}), .a(a));
  p_cond u3 (.y({u[0], t}), .a0(a[0]), .a1(a[1]), .en(en));
  p_two u4 (.y(v[3:2]), .a(a));

  always @(w0 or w1 or v) $display("%0.3f w0=%b w1=%b v=%b", $realtime, w0, w1, v);
  always @(t) $display("%0.3f t=%b", $realtime, t);
  always @(u[0]) $display("%0.3f u0=%b", $realtime, u[0]);

  initial begin
    #100 a = 2'b01;
    #100 a = 2'b10;
    #100 a = 2'b00;
    #1 a = 2'b10;
    #100 en = 1; a = 2'b00;
    #100 a = 2'b11;
    #100 a = 2'b0x;
    #100 $finish;
  end
endmodule
EOF2

cat >gold.txt <<'EOF2'
3.000 w0=z w1=z v=z000
4.000 t=0z
5.000 w0=0 w1=0 v=0000
5.000 u0=0
7.000 t=00
102.000 w0=0 w1=0 v=0111
106.000 t=01
203.000 w0=0 w1=0 v=0000
203.000 t=11
204.000 w0=1 w1=1 v=1000
205.000 u0=1
207.000 t=10
300.000 t=00
304.000 t=10
401.000 t=00
406.000 w0=0 w1=0 v=0000
406.000 u0=0
502.000 t=01
503.000 w0=0 w1=0 v=0111
504.000 t=11
505.000 w0=1 w1=1 v=1111
506.000 u0=1
601.000 t=01
603.000 t=0x
604.000 w0=1 w1=1 v=1xxx
606.000 u0=0
606.000 w0=0 w1=0 v=0xxx
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wo -a path8.v -e --rtl-islands=off path8
nvc --work=wd -a path8.v -e path8
nvc --work=wf -a path8.v -e --sv-engine=fast path8
nvc --work=wm -a path8.v -e --delay=max path8
run o nvc --work=wo -r path8
run d nvc --work=wd -r path8
run f nvc --work=wf -r path8
run m nvc --work=wm -r path8
diff -u gold.txt o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
! grep -q sorry o.raw
! cmp -s o.txt m.txt

# Local variables (logic, packed struct fields) in concatenations are unpacked
# per-bit signals and get exact path delays in all three engines.  Truly packed
# signals (e.g. via hierarchical reference to another module) and memory members
# (unpacked struct fields) keep a precise sorry because they have no per-bit
# kernel driver queue.
cat >path8_sv.sv <<'EOF2'
`timescale 1ns/1ps

module p_two (output [1:0] y, input [1:0] a);
  assign y = a;
  specify
    (a[0] => y[0]) = (2, 3);
    (a[1] => y[1]) = (4, 5);
  endspecify
endmodule

module sub;
  logic r;
endmodule

module path8_vars;
  reg [1:0] a = 0;
  wire w0;
  logic [1:0] r;
  struct packed { logic hi; logic lo; } ps;

  p_two u1 (.y({w0, r[0]}), .a(a));
  p_two u2 (.y({r[1], ps.lo}), .a(a));

  always @(w0 or r or ps.lo)
    $display("%0.3f w0=%b r=%b lo=%b", $realtime, w0, r, ps.lo);

  initial begin
    #100 a = 2'b01;
    #100 a = 2'b10;
    #100 a = 2'b11;
    #100 $finish;
  end
endmodule

module path8_packed;
  reg [1:0] a = 0;
  wire w0;
  sub u_sub();
  p_two u1 (.y({w0, u_sub.r}), .a(a));
  initial begin #10 a = 2'b01; #10 $display("%b %b", w0, u_sub.r); $finish; end
endmodule

module path8_mem;
  reg [1:0] a = 0;
  wire w0;
  struct { logic w1; } s;
  p_two u1 (.y({w0, s.w1}), .a(a));
  initial begin #10 a = 2'b01; #10 $display("%b %b", w0, s.w1); $finish; end
endmodule
EOF2

cat >gold_vars.txt <<'EOF2'
3.000 w0=z r=z0 lo=0
5.000 w0=0 r=00 lo=0
102.000 w0=0 r=01 lo=1
203.000 w0=0 r=00 lo=0
204.000 w0=1 r=10 lo=0
302.000 w0=1 r=11 lo=1
EOF2

nvc --work=wsv_o -a path8_sv.sv -e --rtl-islands=off path8_vars
nvc --work=wsv_d -a path8_sv.sv -e path8_vars
nvc --work=wsv_f -a path8_sv.sv -e --sv-engine=fast path8_vars
run svo nvc --work=wsv_o -r path8_vars
run svd nvc --work=wsv_d -r path8_vars
run svf nvc --work=wsv_f -r path8_vars
diff -u gold_vars.txt svo.txt
diff -u svo.txt svd.txt
diff -u svo.txt svf.txt

nvc --work=wpk -a path8_sv.sv -e path8_packed -r > pk.raw 2>&1 && exit 1
grep -q "sorry, a module path delay to an output port connected to a packed variable is not supported" pk.raw
nvc --work=wpkn -a path8_sv.sv -e --no-specify path8_packed -r > pkn.raw 2>&1
grep -q '^0 1$' pkn.raw

nvc --work=wmm -a path8_sv.sv -e path8_mem -r > mm.raw 2>&1 && exit 1
grep -q "sorry, a module path delay to an output port connected to a member held in memory is not supported" mm.raw
