set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# A huge island function (more than 32768 JIT IR instructions) is first
# compiled without optimisation and compiled again with optimisation once
# hot; the optimised code shares the relocation table of the unoptimised
# code, and a second run installs it from the code cache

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

gen reopt1_big 500 >reopt1.sv
cat >>reopt1.sv <<'EOF2'
module reopt1;
  logic clk = 0;
  logic [31:0] a = 0, b = 1, q;
  reopt1_big u(.clk, .a, .b, .q);
  always #1 clk = ~clk;
  always @(posedge clk) begin a <= a + 1; b <= b ^ a; end
  initial begin
    #200 $display("q=%h", q);
    $finish;
  end
endmodule
EOF2

export NVC_RTL_ISLANDS=hier   # Also under NVC_RTL_ISLANDS=off gates
nvc -a reopt1.sv -e reopt1

export NVC_JIT_CACHE_DIR="$(pwd)/jcache" NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0
rm -rf "$NVC_JIT_CACHE_DIR"

NVC_JIT_REOPT_THRESHOLD=0 nvc -r reopt1 >plain.txt 2>&1
grep -q '^q=' plain.txt
rm -rf "$NVC_JIT_CACHE_DIR"

NVC_JIT_REOPT_THRESHOLD=5 NVC_JIT_LOG=1 nvc -r reopt1 >log1.txt 2>&1
grep -i 'reopt1_big.*island.* O0\]' log1.txt
grep -i 'reopt1_big.*island.*irs\] \[cache miss\]' log1.txt
grep 'is hot: recompiling with optimisation' log1.txt
(grep '^q=' plain.txt) > ps1.tmp || true
grep '^q=' log1.txt | diff - ps1.tmp

NVC_JIT_REOPT_THRESHOLD=5 NVC_JIT_LOG=1 nvc -r reopt1 >log2.txt 2>&1
grep -i 'reopt1_big.*island.*irs\] \[cache hit' log2.txt
! grep 'is hot: recompiling' log2.txt
(grep '^q=' plain.txt) > ps1.tmp || true
grep '^q=' log2.txt | diff - ps1.tmp
