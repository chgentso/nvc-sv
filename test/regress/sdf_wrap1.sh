set -xe

# INTERCONNECT and PORT whose destination is a pin of a leaf one or more
# wrapper modules below the instance of the cell: the delay applies at that
# leaf pin and no other load of the net, also when the wrapper port and the
# leaf pin are the same net.

cat >wrap1.v <<'EOF2'
`timescale 1ps/1ps
module leaf (output reg q, input clk, input d);
  initial q = 0;
  always @(posedge clk) q <= d;
endmodule

module bufx (output o, input i);
  buf (o, i);
  specify (i => o) = (0, 0); endspecify
endmodule

// Two loads of the same net inside one wrapper
module wrap1 (input wclk, input d, output q, output q2);
  leaf la (.clk(wclk), .d(d), .q(q));
  leaf lb (.clk(wclk), .d(d), .q(q2));
endmodule

// Two levels of wrapper
module wrap2 (input wclk, input d, output q, output q2);
  wrap1 inner (.wclk(wclk), .d(d), .q(q), .q2(q2));
endmodule

module top (input clk, input d, output q0, output q1, output q2,
            output q3, output q4, output q5);
  wire c;
  bufx b (.o(c), .i(clk));
  leaf f (.clk(c), .d(d), .q(q0));
  wrap1 s (.wclk(c), .d(d), .q(q1), .q2(q2));
  wrap2 t (.wclk(c), .d(d), .q(q3), .q2(q5));
  leaf g (.clk(c), .d(d), .q(q4));
endmodule

module wrap1tb;
  reg clk = 0, d = 1;
  wire q0, q1, q2, q3, q4, q5;
  top dut (.clk(clk), .d(d), .q0(q0), .q1(q1), .q2(q2), .q3(q3), .q4(q4), .q5(q5));
  always @(q0) $display("%0t q0=%b", $time, q0);
  always @(q1) $display("%0t q1=%b", $time, q1);
  always @(q2) $display("%0t q2=%b", $time, q2);
  always @(q3) $display("%0t q3=%b", $time, q3);
  always @(q4) $display("%0t q4=%b", $time, q4);
  always @(q5) $display("%0t q5=%b", $time, q5);
  initial begin #100 clk = 1; #5000 $finish; end
endmodule
EOF2

cat >wrap1.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "top") (INSTANCE)
   (DELAY (ABSOLUTE
     (INTERCONNECT b/o f/clk (1000:1000:1000) (1000:1000:1000))
     (INTERCONNECT b/o s/la/clk (2000:2000:2000) (2000:2000:2000))
     (INTERCONNECT b/o t/inner/lb/clk (3000:3000:3000) (3000:3000:3000))
     (PORT s/lb/clk (4000:4000:4000) (4000:4000:4000))
   ))))
EOF2

nvc -a wrap1.v
nvc -e --sdf=wrap1tb.dut=wrap1.sdf --sdf-strict --sdf-log=wrap1.log wrap1tb -r >out.txt
cat wrap1.log out.txt

grep -q "annotated 4 of 4 records, 0 warnings" wrap1.log
grep -qx '1100 q0=1' out.txt     # f
grep -qx '2100 q1=1' out.txt     # s/la only
grep -qx '4100 q2=1' out.txt     # s/lb, same net as la
grep -qx '3100 q5=1' out.txt     # t/inner/lb, two wrappers down
grep -qx '100 q3=1' out.txt      # t/inner/la is not delayed
grep -qx '100 q4=1' out.txt      # g shares the net and is not delayed
