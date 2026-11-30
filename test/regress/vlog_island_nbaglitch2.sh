set -xe

# Two non-blocking assignments to a variable in one time step whose second
# restores the old value (r <= 'x; r <= 0) are two update events: a fused
# always_comb block which reports unique or priority violations runs again
# and reports again when they change the bits it reads, also through a
# constant select, and not when they change only other bits.  Such a block
# sensitive to a whole unpacked array is not fused.  Output and waves must
# be the same as NVC_RTL_ISLANDS=off.

cat >nbaglitch2.sv <<'EOF2'
module nbaglitch2_dut (input logic clk, input logic [1:0] k,
                       output logic [3:0] y1, output logic [3:0] y2,
                       output logic [3:0] y3, output logic [3:0] y4);
  logic [7:0] r1, r2, r3;
  always_comb begin
    y1 = r1[5:2];
    priority case (k)                   // k is 3: always violates
      2'd0: y1 = 4'd0;
    endcase
  end
  always_comb begin
    y2 = r2[3:0];                       // Not woken: only r2[7] changes
    unique case (k)
      2'd1: y2 = 4'd1;
    endcase
  end
  always_comb begin
    y3 = 4'(r3);                        // The whole of r3
    unique0 case (k)
      2'd2: y3 = 4'd2;
      2'd2: y3 = 4'd3;
      2'd3: y3 = 4'd4;
      2'd3: y3 = 4'd5;
    endcase
  end
  logic [3:0] mem [0:3];
  logic [1:0] ix;
  logic [7:0] r4;
  always_comb begin                     // Not fused: sensitive to mem
    y4 = mem[ix] ^ r4[3:0];
    priority if (k == 2'd0) y4 = 4'd0;
  end
  always_ff @(negedge clk) begin
    r4 <= 8'bxxxxxxxx;
    r4 <= 8'h00;
    r1 <= 8'bxxxxxxxx;
    r1 <= 8'h00;
    r2 <= 8'h80;
    r2 <= 8'h00;
    r3 <= 8'h01;
    r3 <= 8'h00;
  end
endmodule

module nbaglitch2;
  logic clk;
  logic [1:0] k = 2'd3;
  wire [3:0] y1, y2, y3, y4;
  nbaglitch2_dut u0 (.*);
  initial begin #1 clk = 1'b0; #9 clk = 1'b1; forever #10 clk = ~clk; end
  initial begin
    #49 $display("T y1=%b y2=%b y3=%b y4=%b", y1, y2, y3, y4);
    $finish;
  end
endmodule
EOF2

strip_date() {
  sed -e '/^\$date/,/\$end/d' "$1" > "$2"
}

run() {
  local tag=$1 work=$2; shift 2
  # Delta cycle numbers may differ (equal per time step)
  env "$@" nvc --work=$work -r nbaglitch2 --wave=$tag.vcd --format=vcd 2>&1 \
     | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' >$tag.txt
  strip_date $tag.vcd $tag.norm
}

NVC_RTL_ISLANDS=off nvc --work=woff -a nbaglitch2.sv -e nbaglitch2
nvc --work=won -a nbaglitch2.sv -e nbaglitch2
NVC_ISLAND_SPEC=0 nvc --work=w0 -a nbaglitch2.sv -e nbaglitch2
run off woff
run def won
run nofast won NVC_ISLAND_FAST=0
run spec0 w0
cat off.txt
test $(grep -c 'priority case violation' off.txt) = 4
test $(grep -c 'priority if violation' off.txt) = 4
test $(grep -c 'unique case violation' off.txt) = 2
test $(grep -c 'unique0 case violation' off.txt) = 4
for t in def nofast spec0; do
  sed -i '/^\*\* Debug: /d' off.txt $t.txt   # debug builds only: JIT code footprint
  # The order of the reports of one time step is free
  sort off.txt >off.srt
  sort $t.txt >$t.srt
  diff -u off.srt $t.srt
  sed -i '/^\*\* Debug: /d' off.norm $t.norm   # debug builds only: JIT code footprint
  diff -u off.norm $t.norm
done
