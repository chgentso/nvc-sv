set -xe

# An SDF DEVICE with twelve values on a flip-flop with module paths from a
# clock and from an asynchronous reset, a distributed delay on its output
# and a zero-width pulse on the reset, must give the same output times as
# the same delays written as specify literals, in the three engines.  The
# output follows the path of the source that changed last (IEEE 1800-2017
# 30.5.1); that the reset pulse and the output change fall in one time step
# is a race (4.7), so the cell's distributed delay differs from the delay
# of the pulse.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >top.sv <<'EOF2'
`timescale 1ns/1ps
module glt (output g, input x);
  wire nx = ~x;
  assign g = x & nx;
endmodule

module dffd (output q, input c, d);
  reg q_r = 0;
  assign #0.05 q = q_r;
  always @(posedge c) q_r <= d;
endmodule

module dffap (output q, input c, d, ar);
  reg q_r = 0;
  assign #0.07 q = q_r;
  always @(posedge c or posedge ar)
    if (ar && ar !== 1'bz) q_r <= 1'b0;
    else q_r <= d;
  specify
    (posedge c => (q : d)) = (0.4, 0.2);
    (posedge ar => (q : 1'b0)) = (0.4, 0.15);
  endspecify
endmodule

module top;
  reg clk = 0, d = 1, dx = 1;
  wire x, g, q;
  dffd u0 (x, clk, dx);
  glt u1 (g, x);
  dffap u2 (q, clk, d, g);
  always @(q) $display("q=%b at %0t", q, $realtime);
  initial begin
    #5 dx = 1'bx;       // x goes 0 to x, then g from 0 to x (a posedge)
    #5 clk = 1;
    #20 $finish;
  end
endmodule
EOF2

sed -e 's/^module dffap /module dffap_b /' \
    -e 's/(posedge c => (q : d)) = (0.4, 0.2)/(posedge c => (q : d)) = (0.4, 0.5, 0.4, 0.4, 0.5, 0.5, 0.4, 0.4, 0.2, 0.5, 0.4, 0.15)/' \
    -e 's/(posedge ar => (q : 1.b0)) = (0.4, 0.15)/(posedge ar => (q : 1'"'"'b0)) = (0.4, 0.5, 0.4, 0.4, 0.5, 0.5, 0.4, 0.4, 0.15, 0.5, 0.4, 0.15)/' \
    -e 's/dffap u2/dffap_b u2/' top.sv > baked.sv
grep -q "0.4, 0.5, 0.4, 0.4" baked.sv

cat >dev.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (DESIGN "top")
 (DIVIDER /)
 (TIMESCALE 1ps)
 (CELL (CELLTYPE "dffap") (INSTANCE u2)
   (DELAY (ABSOLUTE (DEVICE q (400) (500) (400) () (500) (500) () (400) () (500) (400) (150))))
 )
)
EOF2

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

for eng in "off --rtl-islands=off" "def" "fast --sv-engine=fast"; do
  set -- $eng
  n=$1; shift
  nvc --work=ws_$n -a top.sv -e "$@" --sdf=dev.sdf --delay=max top -r 2>&1 \
    | nodebug | grep -v '^\*\* Note: SDF' > sdf_$n.txt
  nvc --work=wb_$n -a baked.sv -e "$@" --delay=max top -r 2>&1 \
    | nodebug > baked_$n.txt
done

# The reference: the kernel with the SDF values
grep -q "^q=1 at 10450" sdf_off.txt
for n in def fast; do
  diff -u sdf_off.txt sdf_$n.txt
done
for n in off def fast; do
  diff -u sdf_off.txt baked_$n.txt
done
