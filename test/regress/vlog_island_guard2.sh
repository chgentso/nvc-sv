set -xe

# A fused always_comb block which reports unique or priority violations
# runs again only when an expression of its implicit sensitivity list
# changes, as without islands: not when a bit of a vector outside the
# selected part changes, not when another element of an unpacked array
# changes, and not when the island runs for an input the block does not
# read.  A block reading a whole unpacked array (dynamic index) is not
# fused.  Output and waves must be the same as NVC_RTL_ISLANDS=off.

cat >guard2.sv <<'EOF2'
module guard2_dut (input logic clk, input logic [7:0] a, input logic [1:0] i0,
                   input logic [1:0] ix, output logic [3:0] y,
                   output logic [3:0] w, output logic [3:0] v,
                   output logic [7:0] q);
  logic       sel;                     // Never assigned: always violates
  logic [3:0] mem [0:3];
  always_comb begin
    y = a[4:1];
    priority case (sel)
      1'b1: y = 4'd0;
    endcase
  end
  always_comb begin
    w = mem[1];
    unique case (sel)
      1'b1: w = 4'd0;
    endcase
  end
  always_comb begin
    v = mem[ix];                       // Sensitive to the whole of mem
    unique0 case (sel)
      1'b1: v = 4'd1;
      1'b0: v = 4'd2;
      default: v = 4'd3;
    endcase
    priority if (sel) v = 4'd4;
  end
  always_ff @(posedge clk) begin
    mem[i0] <= a[3:0];
    q <= {6'd0, i0};
  end
endmodule

module guard2;
  logic clk = 0;
  logic [7:0] a = 8'h00;
  logic [1:0] i0 = 2'd0, ix = 2'd2;
  wire [3:0] y, w, v;
  wire [7:0] q;
  always @(y or w or v or q) $display("%0t y=%b w=%b v=%b q=%h", $time, y, w, v, q);
  guard2_dut d (.*);
  always #5 clk = ~clk;
  initial begin
    #3 a = 8'h01;       // Only a[0]: y's block does not run
    #10 a = 8'h03;      // a[1]: runs
    #10 i0 = 2'd2;      // mem[0] written with the same value, then mem[2]
    #10 i0 = 2'd1;      // mem[1] changes at 35
    #10 a = 8'h13;      // a[4], mem[1] changes at 45
    #10 i0 = 2'd3;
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
  env "$@" nvc --work=$work -r guard2 --wave=$tag.vcd --format=vcd 2>&1 \
     | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' >$tag.txt
  strip_date $tag.vcd $tag.norm
}

NVC_RTL_ISLANDS=off nvc --work=woff -a guard2.sv -e guard2
nvc --work=won -a guard2.sv -e guard2
NVC_ISLAND_SPEC=0 nvc --work=w0 -a guard2.sv -e guard2
run off woff
run def won
run nofast won NVC_ISLAND_FAST=0
run spec0 w0
cat off.txt
test $(grep -c 'priority case violation' off.txt) = 3
test $(grep -c 'unique case violation' off.txt) = 2
for t in def nofast spec0; do
  sed -i '/^\*\* Debug: /d' off.txt $t.txt   # debug builds only: JIT code footprint
  if test "${NVC_SV_ENGINE:-}" = fast || test "${NVC_SV_ENGINE:-}" = core; then
    # The order of the reports of one time step is free (the engine runs
    # the blocks in its own order)
    sort off.txt >off.srt
    sort $t.txt >$t.srt
    diff -u off.srt $t.srt
  else
    diff -u off.txt $t.txt
  fi
  sed -i '/^\*\* Debug: /d' off.norm $t.norm   # debug builds only: JIT code footprint
  diff -u off.norm $t.norm
done
