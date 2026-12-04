set -xe

# Verilog declarations of two-state, enum, packed structure and packed
# multi-dimensional types are dumped as vectors, and the members of an
# interface connected to a port are shown in a scope of the port.

cat >wavevlogtypes1.sv <<'EOS'
typedef enum logic [1:0] {A, B, C} en_t;
typedef struct packed { logic [3:0] a; logic b; } ps_t;
interface wavevlogtypes1_if;
  logic clk;
  logic [7:0] d;
endinterface

module wavevlogtypes1_sub(input ps_t ps, wavevlogtypes1_if i, input logic pl);
  reg [2:0] cnt;
  always @(posedge i.clk) cnt <= cnt + 1;
endmodule

module wavevlogtypes1;
  bit b1; bit [3:0] b4; int n; byte by; en_t e; ps_t ps;
  logic [3:0][1:0] pk2; logic pl;
  wavevlogtypes1_if in0();
  wavevlogtypes1_sub u(ps, in0, pl);
  initial begin
    b1 = 1; b4 = 3; n = 5; by = 2; e = B; ps = 5'h1f; pk2 = 8'hab;
    in0.clk = 0; in0.d = 1;
    repeat (2) #5 in0.clk = ~in0.clk;
    $finish;
  end
endmodule
EOS

for mode in hier off; do
   NVC_RTL_ISLANDS=$mode nvc -a wavevlogtypes1.sv -e wavevlogtypes1 -r \
      --wave=$mode.fst
   fstdump $mode.fst | sed '/^\$date/,/^\$end/d' | sort > $mode.dump
done

diff -u off.dump hier.dump

for v in b1 'b4\[3:0\]' n by 'e\[1:0\]' ps pk2 'u\.cnt\[2:0\]' in0.clk; do
   grep -q "wavevlogtypes1\.$v " hier.dump
done

# Interface port members are aliases of the instance members
for v in u.i.clk u.i.d u.ps u.pl; do
   grep -q "wavevlogtypes1\.$v is aliased" hier.dump
done
