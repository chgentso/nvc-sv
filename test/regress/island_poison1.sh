set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# NVC_ISLAND_LAZY_POISON=1 overwrites the kernel copy of an island signal
# that is not published (pruned outputs and direct wires) with an invalid
# pattern before every island entry, so a read that does not go through the
# sync hooks (VPI/VHPI/Tcl reads, observer attach, process reads of an
# unobserved signal) returns garbage instead of a stale value.  Every
# supported read goes through the hooks, so the output of a design must not
# change; NVC_ISLAND_LAZY_POISON=2 also prints how many signals were poisoned.

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [7:0] d, output logic [7:0] q);
  logic [7:0] acc = 8'd0;
  logic [7:0] sq;
  always_ff @(posedge clk) acc <= acc + d;
  always_comb sq = acc * acc;
  assign q = sq ^ acc;
endmodule

module mid (input logic clk, input logic [7:0] d, output logic [7:0] y);
  logic [7:0] a, b;
  leaf u0 (.clk(clk), .d(d), .q(a));
  leaf u1 (.clk(clk), .d(a), .q(b));
  always_comb y = a + b;
endmodule

module top;
  logic clk = 0;
  logic [7:0] d = 8'd1, y;
  mid m (.clk(clk), .d(d), .y(y));
  always #5 clk = ~clk;
  always @(posedge clk) $display("%0t y=%h", $time, y);
  initial begin
    repeat (12) #10 d = d * 8'd3 + 8'd1;
    #1 $finish;
  end
endmodule
EOF

nvc --work=w -a t.sv -e top
nvc --work=w -r top >plain.txt 2>&1
NVC_ISLAND_LAZY_POISON=2 nvc --work=w -r top >poison.txt 2>&1
grep -v '^ISLAND_POISON:' poison.txt | diff -u plain.txt -

# Signals are only unpublished by the fast islands
if [ "${NVC_ISLAND_FAST:-1}" != 0 ] && [ "${NVC_RTL_ISLANDS:-hier}" != off ]; then
  grep -E '^ISLAND_POISON: [1-9]' poison.txt
fi
grep -q 'y=' plain.txt
