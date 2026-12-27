#!/bin/sh
set -xe

unset NVC_FAST_COMPILE NVC_JIT_TIER2 NVC_SV_ENGINE NVC_JIT_CACHE_DIR
unset NVC_LLVM_VERBOSE NVC_JIT_LOG NVC_JIT_THRESHOLD
unset NVC_SVCORE_SYNC_LLVM NVC_SVCORE_VERIFY_LLVM NVC_SVCORE_LLVM
unset NVC_SVCORE_INTERP NVC_SV_CORE_4S NVC_THREADS NVC_SIM_THREADS
export NVC_SV_CORE_AUTO_MIN_FFS=1 NVC_SV_CORE_AUTO_MIN_VERTS=1
export NVC_JIT_CACHE_DIR="$PWD/jcache"
export NVC_JIT_CACHE_DRAIN=30
export NVC_JIT_LOG=1
export NVC_SVCORE_SYNC_LLVM=1
export NVC_SVCORE_TIER2=0
rm -rf "$NVC_JIT_CACHE_DIR"

# Run enough cycles (> hot_thresh=100) so --fast-compile emits hot [O0]
# entries and normal runs trigger hot [opt] (O2) compilation/cache hits.
cat > fc_cache_tb.sv << 'EOF'
module cli_fast_compile_cache_dut(
  input  logic        clk,
  input  logic        rst,
  input  logic [15:0] a,
  output logic [15:0] acc
);
  always_ff @(posedge clk) begin
    if (rst)
      acc <= 16'd0;
    else
      acc <= acc + a;
  end
endmodule

module cli_fast_compile_cache1;
  logic        clk = 0, rst = 1;
  logic [15:0] a = 16'd3, acc;
  cli_fast_compile_cache_dut dut(clk, rst, a, acc);
  always #5 clk = ~clk;

  integer i;
  initial begin
    @(posedge clk); #1;
    rst = 0;
    for (i = 0; i < 120; i = i + 1) begin
      a = i[15:0] + 16'd1;
      @(posedge clk); #1;
    end
    $display("ACC %h", acc);
    $finish;
  end
endmodule
EOF

nvc --work=w -a fc_cache_tb.sv \
    -e --sv-engine=core cli_fast_compile_cache1

# 1. Cold --fast-compile run must compile hot units at [O0] and MUST NOT
#    populate normal [opt] (O2) cache entries.
nvc --work=w --jit-cache=on --fast-compile \
    -r --fast-compile cli_fast_compile_cache1 > fc.raw 2>&1

# 2. First normal run must miss the O2 key and compile hot units at [opt]
#    (NOT hitting --fast-compile's hot [O0] entry).
nvc --work=w --jit-cache=on \
    -r cli_fast_compile_cache1 > norm1.raw 2>&1

# 3. Second normal run must hit the O2 cache populated by step 2, with zero
#    svcore_llvm cache misses.
nvc --work=w --jit-cache=on \
    -r cli_fast_compile_cache1 > norm2.raw 2>&1

# Normalize CR and wrapped debugf continuation lines (Windows/MSYS2 safe).
norm_log() {
  awk '{
    sub(/\r$/, "")
    if ($0 ~ /^          /) {
      sub(/^ +/, " ")
      line = line $0
    } else {
      if (NR > 1) print line
      line = $0
    }
  } END { if (NR > 0) print line }' "$1" > "$2"
}

norm_log fc.raw fc.log
norm_log norm1.raw norm1.log
norm_log norm2.raw norm2.log

grep -o 'ACC [0-9a-f]*' fc.log    > fc.out
grep -o 'ACC [0-9a-f]*' norm1.log > norm1.out
grep -o 'ACC [0-9a-f]*' norm2.log > norm2.out
test -s fc.out
diff -u fc.out norm1.out
diff -u fc.out norm2.out

# Step 1: --fast-compile compiles hot units at [O0] [cache miss], never [opt].
grep -q 'svcore_llvm .*\[O0\] \[cache miss\]' fc.log
! grep -q 'svcore_llvm .*\[opt\]' fc.log

# Step 2: normal run 1 misses the O2 key and compiles at [opt] [cache miss]
#         (never hitting --fast-compile's hot [O0] entry).
grep -q 'svcore_llvm .*\[opt\] \[cache miss\]' norm1.log
! grep -q 'svcore_llvm .*\[opt\] \[cache hit\]' norm1.log

# Step 3: normal run 2 hits the O2 cache with zero svcore_llvm cache misses.
grep -q 'svcore_llvm .*\[opt\] \[cache hit\]' norm2.log
! grep -q 'svcore_llvm .*\[cache miss\]' norm2.log
