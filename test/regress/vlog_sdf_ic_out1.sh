set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >design.sv <<'EOF2'
`timescale 1ns/1ps

module d_buf (input in, output out);
  specify
    (in => out) = (0.0:0.0:0.0);
  endspecify
  assign out = in;
endmodule

module wrap (input a, output b, input [1:0] v, output [1:0] w);
  wire mid;
  d_buf b0 (.in(a), .out(mid));
  d_buf b1 (.in(mid), .out(b));
  d_buf bv0 (.in(v[0]), .out(w[0]));
  d_buf bv1 (.in(v[1]), .out(w[1]));
endmodule

module top;
  reg a = 0;
  reg [1:0] v = 2'b00;
  wire b;
  wire [1:0] w;
  wrap u (.a(a), .b(b), .v(v), .w(w));
  initial begin
    $sdf_annotate("ic.sdf", u);
    $monitor("t=%0t a=%b b=%b v=%b w=%b", $realtime, a, b, v, w);
    #10 a = 1; v = 2'b11;
    #10 a = 0; v = 2'b01;
    #10 $finish;
  end
endmodule
EOF2

cat >ic.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (DIVIDER .)
  (TIMESCALE 1 ns)
  (CELL (CELLTYPE "wrap") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT a b0.in (0.01))
      (INTERCONNECT b0.out b1.in (0.02))
      (INTERCONNECT b1.out b (0.03))
      (INTERCONNECT v[0] bv0.in (0.01))
      (INTERCONNECT bv0.out w[0] (0.04))
      (INTERCONNECT v[1] bv1.in (0.01))
      (INTERCONNECT bv1.out w[1] (0.07))
    )))
  (CELL (CELLTYPE "d_buf") (INSTANCE b0)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
  (CELL (CELLTYPE "d_buf") (INSTANCE b1)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
  (CELL (CELLTYPE "d_buf") (INSTANCE bv0)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
  (CELL (CELLTYPE "d_buf") (INSTANCE bv1)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
)
EOF2

nvc -a design.sv

nvc --rtl-islands=off -e top 2>elab.err
grep -q 'annotated 11 of 11 records, 0 warnings' elab.err
nvc --rtl-islands=off -r top >ref.txt 2>ref.err
# a->b total: 10 + 100 + 20 + 100 + 30 = 260 ps
grep -q 't=10260 a=1 b=1' ref.txt
grep -q 't=20260 a=0 b=0' ref.txt
# v[0]->w[0]: 10 + 100 + 40 = 150 ps; v[1]->w[1]: 10 + 100 + 70 = 180 ps
grep -q 't=10150 a=1 b=0 v=11 w=01' ref.txt
grep -q 't=10180 a=1 b=0 v=11 w=11' ref.txt
grep -q 't=20180 a=0 b=1 v=01 w=01' ref.txt

nvc -e top
nvc -r top >def.txt 2>def.err
diff -u ref.txt def.txt

nvc --sv-engine=fast -e top
nvc --sv-engine=fast -r top >fast.txt 2>fast.err
diff -u ref.txt fast.txt
