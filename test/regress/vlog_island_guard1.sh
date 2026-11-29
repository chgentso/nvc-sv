set -xe

# A fused always @* or always @(...) block runs only after an event on a
# signal or event expression it waits for, as without islands: not at time
# zero without an event, also in an island not settled before time zero (a
# clock derived by a continuous assignment), not when another bit of the
# signal of a bit-select event expression changes, not when the island runs
# for another reason (a unique case violation is reported once).  Output
# and waves must be the same as NVC_RTL_ISLANDS=off.

cat >guard1.sv <<'EOF2'
module guard1_star (input logic clk, input logic [7:0] a, input logic [2:0] k,
                    output logic [3:0] y, output logic [3:0] z,
                    output logic [1:0] u, output logic [7:0] q);
  logic gclk;
  assign gclk = clk & k[0];            // Island not settled before time zero
  always @* begin
    y = 4'bx;
    if (k[1]) y = 4'd1;
    else y = 4'd0;
  end
  always @(a[7]) z = {3'b000, a[7]};   // Not woken by the other bits of a
  always_comb begin
    u = 2'd0;
    unique case (k)
      3'd1: u = 2'd1;
      3'd2: u = 2'd2;
    endcase
  end
  always_ff @(posedge gclk) q <= a;
endmodule

module guard1;
  logic clk = 0;
  logic [7:0] a;
  logic [2:0] k;
  wire [3:0] y, z;
  wire [1:0] u;
  wire [7:0] q;
  always @(y or z or u or q) $display("%0t y=%b z=%b u=%b q=%h", $time, y, z, u, q);
  guard1_star s (.*);
  always #5 clk = ~clk;
  initial begin
    #3 a = 8'h01; k = 3'd1;
    #10 a = 8'h03;
    #10 a = 8'h83;
    #10 k = 3'd5;
    #10 a = 8'h81;
    #10 k = 3'd3;
    #10 $finish;
  end
endmodule
EOF2

strip_date() {
  sed -e '/^\$date/,/\$end/d' "$1" > "$2"
}

run() {
  local tag=$1 work=$2; shift 2
  # Delta cycle numbers may differ (equal per time step)
  env "$@" nvc --work=$work -r guard1 --wave=$tag.vcd --format=vcd 2>&1 \
     | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' >$tag.txt
  strip_date $tag.vcd $tag.norm
}

NVC_RTL_ISLANDS=off nvc --work=woff -a guard1.sv -e guard1
nvc --work=won -a guard1.sv -e guard1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a guard1.sv -e guard1
run off woff
run def won
run nofast won NVC_ISLAND_FAST=0
run spec0 w0
grep -q '^3 y=0000 z=0000 u=01 q=xx' off.txt
test $(grep -c 'unique case violation' off.txt) = 3
for t in def nofast spec0; do
  sed -i '/^\*\* Debug: /d' off.txt $t.txt   # debug builds only: JIT code footprint
  diff -u off.txt $t.txt
  sed -i '/^\*\* Debug: /d' off.norm $t.norm   # debug builds only: JIT code footprint
  diff -u off.norm $t.norm
done
