set -xe

# Two non-blocking assignments to a register in one time step whose second
# restores the old value (r <= 0; r <= 'x) are two update events.  An
# always @* block of the island which is not fused (it reads an element of
# an unpacked array with a variable index, so it waits on the whole array)
# reads such a register: it must wake up and run, as without islands, also
# when the register has no overwritten value log.  Output and waves must be
# the same as NVC_RTL_ISLANDS=off.

cat >nbaglitch4.sv <<'EOF2'
module nbaglitch4_dut (input logic clk, output logic [3:0] y1,
                       output logic [3:0] y2);
  bit [3:0] mem [0:3];
  bit [1:0] idx;
  logic [7:0] r;
  bit [7:0] q;
  logic [3:0] t1, t2;
  always @* begin
    t1 = mem[idx] | 4'b0001;
    y1 = (r == 8'd0) ? 4'b1111 : t1;
  end
  always @* begin
    t2 = mem[idx] | 4'b0010;
    y2 = q[3:0] | t2;
  end
  always_ff @(posedge clk) begin
    r[2] <= 1'b0;
    r <= 8'bxxxxxxxx;
    q <= 8'h05;
    q <= 8'h00;
  end
endmodule

module nbaglitch4;
  logic clk;
  wire [3:0] y1, y2;
  nbaglitch4_dut u0 (.*);
  always @(y1 or y2) $display("%0t y1=%b y2=%b", $time, y1, y2);
  initial begin #1 clk = 1'b0; #9 clk = 1'b1; forever #10 clk = ~clk; end
  initial begin
    #29 $display("T y1=%b y2=%b", y1, y2);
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
  env "$@" nvc --work=$work -r nbaglitch4 --wave=$tag.vcd --format=vcd 2>&1 \
     | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' >$tag.txt
  strip_date $tag.vcd $tag.norm
}

NVC_RTL_ISLANDS=off nvc --work=woff -a nbaglitch4.sv -e nbaglitch4
nvc --work=won -a nbaglitch4.sv -e nbaglitch4
NVC_ISLAND_SPEC=0 nvc --work=w0 -a nbaglitch4.sv -e nbaglitch4
run off woff
run def won
run nofast won NVC_ISLAND_FAST=0
run spec0 w0
cat off.txt
grep -q '^10 y1=xxx1 y2=0010' off.txt
grep -q '^T y1=xxx1 y2=0010' off.txt
for t in def nofast spec0; do
  sed -i '/^\*\* Debug: /d' off.txt $t.txt   # debug builds only: JIT code footprint
  diff -u off.txt $t.txt
  sed -i '/^\*\* Debug: /d' off.norm $t.norm   # debug builds only: JIT code footprint
  diff -u off.norm $t.norm
done
