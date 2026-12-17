set -xe

# Exiting after $finish while async JIT workers are still compiling (or
# filling IR / hashing MIR for the cold queue) must leave the MIR and
# unit registry alive when a worker is abandoned and end the process via
# _Exit before exit() runs atexit handlers (fbuf_cleanup) or libLLVM C++
# static destructors under the live worker.

cat >exit_async1.sv <<'EOF'
module leaf #(parameter int K = 1) (
  input  logic        clk,
  input  logic [31:0] a,
  input  logic [31:0] b,
  output logic [31:0] q
);
  logic [31:0] y;
  always_comb begin
    logic [31:0] t;
    t = a ^ (b + K);
    t = (t ^ (b << 3)) + {t[7:0], t[31:8]};
    t = (t ^ (a >> 5)) + {t[15:0], t[31:16]};
    t = (t ^ (b + 32'h9e3779b9)) + {t[11:0], t[31:12]};
    y = t;
  end
  always_ff @(posedge clk) q <= y;
endmodule

module exit_async1;
  logic clk = 0;
  logic [31:0] a = 32'h12345678, b = 32'h9abcdef0;
  logic [31:0] q0, q1, q2, q3;

  leaf #(.K(1)) u0(.clk, .a, .b, .q(q0));
  leaf #(.K(2)) u1(.clk, .a, .b, .q(q1));
  leaf #(.K(3)) u2(.clk, .a, .b, .q(q2));
  leaf #(.K(4)) u3(.clk, .a, .b, .q(q3));

  always #1 clk = ~clk;
  always @(posedge clk) begin
    a <= a + 32'd1;
    b <= b ^ a;
  end

  initial begin
    #40 $display("q=%h", q0 ^ q1 ^ q2 ^ q3);
    $finish;
  end
endmodule
EOF

export NVC_JIT_THRESHOLD=1
export NVC_JIT_WORKERS=4
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"

# 1. Fast engine (--sv-engine=fast), with and without --wave (run variant)
rm -rf work_fast "$NVC_JIT_CACHE_DIR"
nvc --work=work_fast --sv-engine=fast -a exit_async1.sv -e exit_async1
NVC_JIT_SLOW_COMPILE=400 timeout 10 nvc --work=work_fast --sv-engine=fast -r exit_async1 >log_fast.txt 2>&1
grep '^q=' log_fast.txt

rm -rf "$NVC_JIT_CACHE_DIR"
NVC_JIT_SLOW_COMPILE=400 timeout 10 nvc --work=work_fast --sv-engine=fast -r --wave=out.fst exit_async1 >log_fast_w.txt 2>&1
grep '^q=' log_fast_w.txt

# 2. Core engine (--sv-engine=core): exercises cold-MIR background workers
rm -rf work_core "$NVC_JIT_CACHE_DIR"
nvc --work=work_core --sv-engine=core -a exit_async1.sv -e exit_async1
NVC_JIT_SLOW_COMPILE=400 timeout 10 nvc --work=work_core --sv-engine=core -r exit_async1 >log_core.txt 2>&1
grep '^q=' log_core.txt

# Ensure all three runs agree on the final value
q_fast=$(grep '^q=' log_fast.txt)
q_fast_w=$(grep '^q=' log_fast_w.txt)
q_core=$(grep '^q=' log_core.txt)
[ "$q_fast" = "$q_fast_w" ]
[ "$q_fast" = "$q_core" ]
