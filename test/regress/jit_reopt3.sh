set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# A simulation that ends while a JIT worker is still compiling does not wait
# for it: a compile by the code generator cannot be interrupted and its
# result is no longer wanted (a block of 30k JIT IR instructions of a
# generated process takes 20 s to optimise)

gen() {
  echo "module $1 (input logic clk, input logic [31:0] a, input logic [31:0] b,"
  echo "           output logic [31:0] q);"
  echo "  logic [31:0] y;"
  echo "  always_comb begin"
  echo "    logic [31:0] t;"
  echo "    t = a;"
  i=1
  while [ $i -le $2 ]; do
    r=$((i % 31))
    echo "    t = (t ^ (b + 32'd$i)) + {t[$r:0], t[31:$((r + 1))]};"
    i=$((i + 1))
  done
  echo "    y = t;"
  echo "  end"
  echo "  always_ff @(posedge clk) q <= y;"
  echo "endmodule"
}

gen reopt3_big 20 >reopt3.sv
cat >>reopt3.sv <<'EOF2'
module reopt3;
  logic clk = 0;
  logic [31:0] a = 0, b = 1, q;
  reopt3_big u(.clk, .a, .b, .q);
  always #1 clk = ~clk;
  always @(posedge clk) begin a <= a + 1; b <= b ^ a; end
  initial begin
    #2000 $display("q=%h", q);
    $finish;
  end
endmodule
EOF2

export NVC_RTL_ISLANDS=hier   # Also under NVC_RTL_ISLANDS=off gates
nvc -a reopt3.sv -e reopt3

export NVC_JIT_THRESHOLD=1
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"
rm -rf "$NVC_JIT_CACHE_DIR"

# NVC_JIT_SLOW_COMPILE stands for a compile that takes 20 s; well under that
export NVC_JIT_SLOW_COMPILE=20000
timeout 10 nvc -r reopt3 >log.txt 2>&1
grep '^q=' log.txt
