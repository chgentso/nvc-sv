set -xe

# Two non-blocking assignments to a variable in one time step whose second
# restores the old value (r <= 0; r <= 'x) are two update events: a fused
# always @(...) or always @* block still waiting for its first event runs
# when it waits on the bits they change, also through a constant select,
# and not when they change only other bits.  Output and waves must be the
# same as NVC_RTL_ISLANDS=off.

cat >nbaglitch1.sv <<'EOF2'
module nbaglitch1_dut (input logic clk, output logic [15:0] s6,
                       output logic [3:0] s1, output logic [3:0] s2,
                       output logic [3:0] s3);
  logic [2:0] r0;
  logic [3:0] r1, r2, r3;
  always @* s6 = (^r0[2 -: 3]);         // The whole of r0
  always @(r1[1:0]) s1 = {2'b01, r1[1:0]};
  always @(r2[3]) s2 = {3'b001, r2[3]};  // Not woken: r2[0] changes
  always @(r3) s3 = r3;
  always_ff @(posedge clk) begin
    r0 <= 14'b00000000000000;
    r0 <= 18'bxxxxxxxxxxxxxxxxxx;
    r1 <= 4'b0000;
    r1 <= 4'bxxxx;
    r2 <= 4'bxxx0;
    r2 <= 4'bxxxx;
    r3 <= 4'b1111;
    r3 <= 4'bxxxx;
  end
endmodule

module nbaglitch1;
  logic clk;
  wire [15:0] s6;
  wire [3:0]  s1, s2, s3;
  nbaglitch1_dut u0 (.*);
  always @(s6 or s1 or s2 or s3) $display("%0t s6=%b s1=%b s2=%b s3=%b", $time, s6, s1, s2, s3);
  initial begin #1 clk = 1'b0; #9 clk = 1'b1; forever #10 clk = ~clk; end
  initial begin
    #29 $display("T s6=%b s1=%b s2=%b s3=%b", s6, s1, s2, s3);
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
  env "$@" nvc --work=$work -r nbaglitch1 --wave=$tag.vcd --format=vcd 2>&1 \
     | sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' >$tag.txt
  strip_date $tag.vcd $tag.norm
}

NVC_RTL_ISLANDS=off nvc --work=woff -a nbaglitch1.sv -e nbaglitch1
nvc --work=won -a nbaglitch1.sv -e nbaglitch1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a nbaglitch1.sv -e nbaglitch1
run off woff
run def won
run nofast won NVC_ISLAND_FAST=0
run spec0 w0
cat off.txt
grep -q '^T s6=000000000000000x s1=01xx s2=xxxx s3=xxxx' off.txt
for t in def nofast spec0; do
  sed -i '/^\*\* Debug: /d' off.txt $t.txt   # debug builds only: JIT code footprint
  diff -u off.txt $t.txt
  sed -i '/^\*\* Debug: /d' off.norm $t.norm   # debug builds only: JIT code footprint
  diff -u off.norm $t.norm
done
