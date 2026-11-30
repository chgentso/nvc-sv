set -xe

# The values of island signals written to a waveform dump when they change
# (vectors of two- and four-state values, a wide vector, single bits, a
# memory word and a net driven by a continuous assignment) are those of
# NVC_RTL_ISLANDS=off.

cat >waveisl1.sv <<'EOF'
module waveisl1_reg #(parameter W = 8, parameter INC = 1)
   (input clk, input rst, output logic [W-1:0] q, output logic odd);
  always @(posedge clk or posedge rst)
    if (rst) q <= '0;
    else q <= q + INC;
  assign odd = q[0];
endmodule

module waveisl1_x (input clk, input [3:0] d, output logic [3:0] q);
  always @(posedge clk) q <= d;
endmodule

module waveisl1_mem (input clk, input [1:0] a, input [7:0] d,
                     output logic [7:0] r);
  logic [7:0] m [0:3];
  always @(posedge clk) begin
    m[a] <= d;
    r <= m[a];
  end
endmodule

module waveisl1;
  logic clk = 0, rst = 1;
  logic [3:0] d = 4'b0101;
  logic [1:0] a = 0;
  logic [7:0] md = 8'h5a;
  wire [7:0] q8;
  wire [69:0] q70;
  wire [3:0] qx;
  wire [7:0] r;
  wire odd8, odd70;
  wire [7:0] sum = q8 + r;

  waveisl1_reg #(8, 1) u8 (.clk, .rst, .q(q8), .odd(odd8));
  waveisl1_reg #(70, 3) u70 (.clk, .rst, .q(q70), .odd(odd70));
  waveisl1_x ux (.clk, .d, .q(qx));
  waveisl1_mem um (.clk, .a, .d(md), .r);

  always #5 clk = ~clk;

  initial begin
    #12 rst = 0;
    #20 d = 4'bx01z;
    #10 d = 4'b1100;
    a = 1; md = 8'hc3;
    #10 a = 2;
    #10 a = 1; d = 4'bzzzz;
    #40 d = 4'b0011;
    #1 $finish;
  end
endmodule
EOF

norm() {
   fstdump "$1" | sed '/^\$date/,/^\$end/d' | LC_ALL=C sort -s -k1,1 -k2,2
}

run_mode() {
   mkdir -p $1
   ( cd $1
     export NVC_RTL_ISLANDS=$2
     nvc -a ../waveisl1.sv -e waveisl1
     nvc -r --wave=w.fst waveisl1 >run.txt 2>&1
     norm w.fst >w.dump )
}

run_mode fast hier
run_mode off off

diff -u off/w.dump fast/w.dump
grep -q 'waveisl1.q70' off/w.dump
grep -q 'waveisl1.qx.*x' off/w.dump
