set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# A huge island function with a very long basic block keeps its
# unoptimised code: optimised code generation time grows faster than
# linearly with the block length and cannot be interrupted, so a
# simulation ending while it ran would wait for it at exit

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

gen reopt2_big 1500 >reopt2.sv
cat >>reopt2.sv <<'EOF2'
module reopt2;
  logic clk = 0;
  logic [31:0] a = 0, b = 1, q;
  reopt2_big u(.clk, .a, .b, .q);
  always #1 clk = ~clk;
  always @(posedge clk) begin a <= a + 1; b <= b ^ a; end
  initial begin
    #200 $display("q=%h", q);
    $finish;
  end
endmodule
EOF2

export NVC_RTL_ISLANDS=hier   # Also under NVC_RTL_ISLANDS=off gates
nvc -a reopt2.sv -e reopt2

export NVC_JIT_CACHE_DIR="$(pwd)/jcache" NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0
rm -rf "$NVC_JIT_CACHE_DIR"

NVC_JIT_REOPT_THRESHOLD=1 NVC_JIT_LOG=1 nvc -r reopt2 >log.txt 2>&1
grep -i 'reopt2_big.*island.* O0 only\]' log.txt
! grep 'is hot: recompiling' log.txt
grep '^q=' log.txt
