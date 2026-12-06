set -xe

# Struct, interface and modport ports of a child instance are dumped as
# aliases of the connected data, with the same signals and values in every
# engine.  Unpacked structures are dumped as struct scopes via the sampler.

cat >wavevlogport3.sv <<'EOS'
typedef struct packed { logic [3:0] a; logic b; } ps_t;
typedef struct { logic [3:0] a; logic b; } us_t;
interface wavevlogport3_if;
  logic clk;
  logic [7:0] d;
  modport mp(input clk, output d);
endinterface

module wavevlogport3_sub(input ps_t ps, input us_t us, wavevlogport3_if i,
                         wavevlogport3_if.mp m, input logic pl,
                         input ps_t pc, output ps_t pso);
  reg [2:0] cnt;
  always @(posedge i.clk) cnt <= cnt + 1;
  assign pso = ps;
endmodule

module wavevlogport3;
  ps_t ps; us_t us; logic pl; ps_t pso;
  wavevlogport3_if in0(), in1();
  wavevlogport3_sub u(ps, us, in0, in1.mp, pl, 5'h3, pso);
  initial begin
    ps = 5'h1f; us.a = 3; us.b = 1; pl = 1; in0.clk = 0; in1.clk = 0;
    repeat (2) #5 in0.clk = ~in0.clk;
    #1 ps = 5'h02;
    $finish;
  end
endmodule
EOS

run() {
   name=$1; shift
   env "$@" nvc -a wavevlogport3.sv -e wavevlogport3 -r --wave=$name.fst 2>$name.err
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort > $name.dump
}

run auto NVC_RTL_ISLANDS=hier
run isl NVC_RTL_ISLANDS=hier NVC_SV_ENGINE=islands
run off NVC_RTL_ISLANDS=off
run full NVC_ACCESS=full

diff -u auto.dump isl.dump
diff -u auto.dump off.dump
diff -u auto.dump full.dump

for v in u.i.clk u.i.d u.m.clk u.m.d u.ps u.pl u.pso; do
   grep -q "wavevlogport3\.$v is aliased" auto.dump
done
grep -q 'wavevlogport3\.u\.pc 00011' auto.dump
grep -q 'wavevlogport3\.u\.cnt\[2:0\] ' auto.dump
grep -q 'wavevlogport3\.pso 00010' auto.dump

# Unpacked structure: dumped as struct scope with members, no skip note
grep -q 'wavevlogport3\.us\.a\[3:0\] 0011' auto.dump
grep -q 'wavevlogport3\.us\.b 1' auto.dump
if grep -q 'unpacked structures and unions are not dumped' auto.err; then exit 1; fi
