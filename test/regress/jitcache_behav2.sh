# Copyright (C) 2026  Christos Gentsos
set -xe

# Behavioral JIT tier-up exclusions:
# SV wiring wrappers (V_PORT_MAP, V_ASSIGN, V_GATE_INST, V_NET_DECL, V_TCHECK)
# and NVC.VERILOG.* runtime helpers (RESOLVE, DECODE_NET, ENCODE_NET, etc.)
# must NOT trigger behavioral O2 tier-up even after >1500 invocations, while
# genuine hot SV behavioral functions continue to tier up cleanly.

unset NVC_FAST_COMPILE NVC_JIT_BEHAV_OPT NVC_JIT_BEHAV_REOPT NVC_JIT_HOST_CPU

CDIR="$(pwd)/jcache_behav2"
rm -rf "$CDIR"

cat >behav2.sv <<'EOF2'
module leaf_wire (
  input  wire [7:0] a,
  input  wire [7:0] b,
  output wire [7:0] y
);
  wire [7:0] g;
  xor u_g0(g[0], a[0], b[0]);
  xor u_g1(g[1], a[1], b[1]);
  xor u_g2(g[2], a[2], b[2]);
  xor u_g3(g[3], a[3], b[3]);
  assign g[7:4] = a[7:4] ^ b[7:4];
  assign y = g + (a & 8'h55) + (b | 8'h0f);
endmodule

module behav2_tb;
  reg  [7:0] d1, d2;
  reg        en1, en2;
  wire [7:0] bus;
  wire [7:0] y;

  // Multi-driver resolved wire invokes NVC.VERILOG.RESOLVE* / DECODE_NET / ENCODE_NET
  assign bus = en1 ? d1 : 8'bz;
  assign bus = en2 ? d2 : 8'bz;

  // Port-map expression creates a V_PORT_MAP wrapper process
  leaf_wire u_leaf (.a(bus), .b(d2 ^ 8'h3c), .y(y));

  function automatic int hot_mix(input int x, input int k);
    int acc;
    int j;
    begin
      acc = x ^ k;
      for (j = 0; j < 8; j = j + 1) begin
        acc = ((acc * 33) + j * 7 + k) & 32'h0000ffff;
        if ((acc & 1) == 0)
          acc = acc ^ 32'h00005a5a;
        else
          acc = (acc + 19) & 32'h0000ffff;
      end
      hot_mix = acc;
    end
  endfunction

  integer i;
  integer acc;
  initial begin
    d1 = 8'h11; d2 = 8'h22; en1 = 1'b1; en2 = 1'b0; acc = 0;
    for (i = 0; i < 1500; i = i + 1) begin
      d1 = (d1 + 8'd3) ^ i[7:0];
      d2 = (d2 + 8'd5) ^ (i[7:0] >> 1);
      en1 = i[0];
      en2 = ~i[0];
      #1;
      acc = (acc + y + hot_mix(y, i)) & 32'h00ffffff;
    end
    $display("acc=%0d", acc);
    $finish;
  end
endmodule
EOF2

nvc-sv --sv-engine=islands -a behav2.sv -e behav2_tb

export NVC_JIT_THRESHOLD=10
export NVC_JIT_ASYNC=0
export NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$CDIR"

nvc-sv -r behav2_tb > run.out 2> run.log
grep -q "^acc=" run.out

# NVC.VERILOG.* helpers must have been compiled (confirming resolution ran),
# but must NEVER trigger behavioral tier-up to O1/O2.
grep -q "NVC\.VERILOG\.RESOLVE" run.log
if grep -E "NVC\.VERILOG\..*(behavioral tier-up|behav O[12])" run.log; then
  echo "FAIL: unexpected behavioral tier-up for NVC.VERILOG.* helper"
  exit 1
fi

# SV continuous-assign, port-map, and gate wrappers must NEVER trigger tier-up.
if grep -E "(assign#|port#|gate#|u_g[0-3]).*(behavioral tier-up|behav O[12])" run.log; then
  echo "FAIL: unexpected behavioral tier-up for SV wiring wrapper"
  exit 1
fi

# Genuine hot SV behavioral function MUST still tier up to O2.
grep -q "hot_mix.*is hot: behavioral tier-up to O2" run.log

# Warm run produces identical output with cached behav O2 for hot_mix and no new tier-ups
nvc-sv -r behav2_tb > warm.out 2> warm.log
diff -u run.out warm.out
grep -q "hot_mix.*\[cache hit\].*\[behav O2\]" warm.log
if grep -q "behavioral tier-up" warm.log; then
  echo "FAIL: unexpected behavioral tier-up on warm run"
  exit 1
fi

rm -rf "$CDIR"
