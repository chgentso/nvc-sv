set -xe

# A record that matched but cannot be applied is not counted as annotated:
# it is a warning, counted apart, and an error with --sdf-strict.

cat >apply1.v <<'EOF2'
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
module apply1 (input wclk, input d, output q, output q2);
  leaf la (.clk(wclk), .d(d), .q(q));
  leaf lb (.clk(wclk), .d(d), .q(q2));
endmodule

// Two levels of wrapper
module wrap2 (input wclk, input d, output q, output q2);
  apply1 inner (.wclk(wclk), .d(d), .q(q), .q2(q2));
endmodule

module top (input clk, input d, output q0, output q1, output q2,
            output q3, output q4, output q5);
  wire c;
  bufx b (.o(c), .i(clk));
  leaf f (.clk(c), .d(d), .q(q0));
  apply1 s (.wclk(c), .d(d), .q(q1), .q2(q2));
  wrap2 t (.wclk(c), .d(d), .q(q3), .q2(q5));
  leaf g (.clk(c), .d(d), .q(q4));
endmodule

module apply1tb;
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

# A driver that does not drive the load matches nothing: not applied
nvc -a apply1.v

cat >bad.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
 (CELL (CELLTYPE "top") (INSTANCE)
   (DELAY (ABSOLUTE
     (INTERCONNECT b/o f/clk (1000:1000:1000) (1000:1000:1000))
     (INTERCONNECT clk g/d (7:7:7) (7:7:7))
     (INTERCONNECT clk s/la/d (9:9:9) (9:9:9))
   ))))
EOF2

nvc -e --sdf=apply1tb.dut=bad.sdf apply1tb 2>err.txt
cat err.txt
grep -q "annotated 1 of 3 records, 2 matched but not applied, 2 warnings" err.txt
grep -q "INTERCONNECT clk g.d matched but no delay could be applied" err.txt

! nvc -e --sdf=apply1tb.dut=bad.sdf --sdf-strict apply1tb 2>err.txt
cat err.txt
grep -q "Error: SDF: INTERCONNECT clk s.la.d matched but no delay" err.txt
