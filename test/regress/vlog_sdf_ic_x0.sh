set -xe

# Verify SDF INTERCONNECT and IOPATH chains driven by an uninitialized reg (x)
# settle from z to x immediately at time 0 (init phase) instead of reporting z
# until the cumulative z->x delay expires, while still delaying later x->0/0->1
# transitions normally.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >design.sv <<'EOF2'
`timescale 1ns/1ps

module buf_c (input in, output out);
  specify
    (in => out) = (0.0);
  endspecify
  assign out = in;
endmodule

module wrap (input a, output b, input [1:0] v, output [1:0] w);
  wire mid;
  buf_c b0 (.in(a), .out(mid));
  buf_c b1 (.in(mid), .out(b));
  buf_c bv0 (.in(v[0]), .out(w[0]));
  buf_c bv1 (.in(v[1]), .out(w[1]));
endmodule

module top;
  reg a;
  reg [1:0] v;
  wire b;
  wire [1:0] w;

  wrap u (.a(a), .b(b), .v(v), .w(w));

  initial begin
    $sdf_annotate("ic.sdf", u);
    $monitor("t=%0t a=%b b=%b v=%b w=%b", $realtime, a, b, v, w);
    #5;
    a <= 1'b0;
    v <= 2'b00;
    #10;
    a <= 1'b1;
    v <= 2'b11;
    #10;
    $finish(0);
  end
endmodule
EOF2

cat >ic.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DIVIDER .) (TIMESCALE 1ns)
  (CELL (CELLTYPE "wrap") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT a b0.in (0.02))
      (INTERCONNECT b0.out b1.in (0.02))
      (INTERCONNECT b1.out b (0.02))
      (INTERCONNECT v[0] bv0.in (0.01))
      (INTERCONNECT bv0.out w[0] (0.01))
      (INTERCONNECT v[1] bv1.in (0.03))
      (INTERCONNECT bv1.out w[1] (0.03))
    )))
  (CELL (CELLTYPE "buf_c") (INSTANCE b0)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
  (CELL (CELLTYPE "buf_c") (INSTANCE b1)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
  (CELL (CELLTYPE "buf_c") (INSTANCE bv0)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
  (CELL (CELLTYPE "buf_c") (INSTANCE bv1)
    (DELAY (ABSOLUTE (IOPATH in out (0.1)))))
)
EOF2

nvc -a design.sv

check_out() {
  local f=$1
  grep -qx 't=0 a=x b=x v=xx w=xx' "$f"
  grep -qx 't=5120 a=0 b=x v=00 w=x0' "$f"
  grep -qx 't=5160 a=0 b=x v=00 w=00' "$f"
  grep -qx 't=5260 a=0 b=0 v=00 w=00' "$f"
  grep -qx 't=15260 a=1 b=1 v=11 w=11' "$f"
}

nvc -e top
nvc -r top >def.txt
check_out def.txt

nvc --rtl-islands=off -e top
nvc --rtl-islands=off -r top >off.txt
diff -u def.txt off.txt

nvc --sv-engine=fast -e top
nvc --sv-engine=fast -r top >fast.txt
diff -u def.txt fast.txt

nvc --sv-engine=core -e top
nvc --sv-engine=core -r top >core.txt
diff -u def.txt core.txt
