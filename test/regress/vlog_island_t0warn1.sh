set -xe

# An always_comb block of an island that assigns nothing the island
# publishes still runs once at time zero, so its deferred priority case
# violation is reported at time zero (not at the next evaluation of the
# island), and only once.  Reports are compared without delta cycle
# numbers.

cat >t0warn1.sv <<'EOF2'
module t0warn1_dut (input logic [2:0] a, output logic [3:0] y);
  always_comb begin
    priority casez (3'b000)          // No item matches
      3'b1??: ;
    endcase
  end
  assign y = {1'b0, a};
endmodule

module t0warn1;
  logic [2:0] a;
  wire [3:0] y;
  t0warn1_dut u (.*);
  initial begin #2 a = 3'd1; #1 $display("y=%h", y); $finish; end
endmodule
EOF2

nodelta() {
  sed -e 's/\(ns\|ms\)+[0-9]*:/\1:/' "$1"
}

NVC_RTL_ISLANDS=off nvc --work=woff -a t0warn1.sv -e t0warn1 -r >off.txt 2>&1
nvc --work=won -a t0warn1.sv -e t0warn1 -r >def.txt 2>&1
nvc --work=won -r --no-island-fast t0warn1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a t0warn1.sv -e t0warn1 -r >spec0.txt 2>&1
grep -q '0ms+1: priority case violation' off.txt
for t in def nofast spec0; do
  (nodelta off.txt) > ps1.tmp || true
  (nodelta $t.txt) > ps2.tmp || true
  diff -u ps1.tmp ps2.tmp
done
