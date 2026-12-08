set -xe

# INTERCONNECT between buses: a driver connected to a part select, a load
# reached through a concatenation, a part select, a bit select and a wire
# that is assigned from a port of the wrapper.  Every record must be
# applied, to its own bit only.

cat >wrap2.v <<'EOF2'
`timescale 1ps/1ps
module leafp (output reg q, input clk);
  initial q = 0;
  always @(posedge clk) q <= 1;
endmodule

module drv (output [3:0] o, input i);
  assign o = {4{i}};
endmodule

module wrapp (input [4:0] a, output q0, output q1, output q2);
  wire a2;
  assign a2 = a[2];
  leafp l0 (.clk(a[0]), .q(q0));
  leafp l1 (.clk(a[1]), .q(q1));
  leafp l2 (.clk(a2), .q(q2));
endmodule

module wrap2;
  reg clk = 0;
  wire [8:5] bus;
  wire q0, q1, q2;
  drv d (.o(bus), .i(clk));
  wrapp w (.a({1'b0, bus[8:5]}), .q0(q0), .q1(q1), .q2(q2));
  always @(q0) $display("%0t q0=%b", $time, q0);
  always @(q1) $display("%0t q1=%b", $time, q1);
  always @(q2) $display("%0t q2=%b", $time, q2);
  initial begin #100 clk = 1; #5000 $finish; end
endmodule
EOF2

cat >wrap2.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "wrap2") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "wrap2") (INSTANCE)
   (DELAY (ABSOLUTE
     (INTERCONNECT d/o[2] w/l2/clk (3000:3000:3000) (3000:3000:3000))
     (INTERCONNECT d/o[1] w/l1/clk (2000:2000:2000) (2000:2000:2000))
   ))))
EOF2

nvc -a wrap2.v
nvc -e --sdf=wrap2.sdf --sdf-strict --sdf-log=wrap2.log wrap2 -r >out.txt
cat wrap2.log out.txt

grep -q "annotated 2 of 2 records, 0 warnings" wrap2.log
grep -qx '100 q0=1' out.txt
grep -qx '2100 q1=1' out.txt
grep -qx '3100 q2=1' out.txt

# The name of an instance may itself contain dots (flattened netlists)
cat >dots.v <<'EOF2'
`timescale 1ps/1ps
module bufd (output o, input i);
  assign o = i;
endmodule
module leafd (output reg q, input clk);
  initial q = 0;
  always @(posedge clk) q <= 1;
endmodule
module dots2;
  reg clk = 0;
  wire n, q;
  bufd \core.drv (.o(n), .i(clk));
  leafd ld (.clk(n), .q(q));
  always @(q) $display("%0t q=%b", $time, q);
  initial begin #100 clk = 1; #5000 $finish; end
endmodule
EOF2

cat >dots.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "dots2") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "dots2") (INSTANCE)
   (DELAY (ABSOLUTE
     (INTERCONNECT core.drv/o ld/clk (1500:1500:1500) (1500:1500:1500))
   ))))
EOF2

nvc -a dots.v
nvc -e --sdf=dots.sdf --sdf-strict --sdf-log=dots.log dots2 -r >dots.txt
cat dots.log dots.txt
grep -q "annotated 1 of 1 records, 0 warnings" dots.log
grep -qx '1600 q=1' dots.txt
