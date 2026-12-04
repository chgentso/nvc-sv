set -xe

# The changes made in the time step that runs $finish complete the delta
# cycle of $finish in every engine: continuous assignments (also through
# ports), non-blocking assignments and the waveform dump, as with
# --rtl-islands=off.  A process woken by them would need another delta
# cycle, which is not run.

cat >vlog_finish_step1.sv <<'EOS'
typedef struct packed { logic [3:0] a; logic b; } ps_t;

module vlog_finish_step1_sub(input ps_t ps, output ps_t pso);
  assign pso = ps;
endmodule

module vlog_finish_step1;
  ps_t ps, pso;
  logic [4:0] v, n;
  wire [4:0] w, x, y;
  assign w = v;
  assign x = w + 1;
  assign y = n;
  vlog_finish_step1_sub u(ps, pso);
  initial begin
    ps = 5'h1f; v = 1; n = 1;
    #5 ps = 5'h02; v = 2; n <= 3;
    $strobe("not printed");
    $finish;
  end
  final $display("final ps=%h pso=%h v=%0d w=%0d x=%0d n=%0d y=%0d",
                 ps, pso, v, w, x, n, y);
endmodule
EOS

run() {
   name=$1; shift
   env "$@" nvc -a vlog_finish_step1.sv -e vlog_finish_step1 \
       -r --wave=$name.fst >$name.out 2>&1
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort > $name.dump
}

run off NVC_RTL_ISLANDS=off
run auto
run hier NVC_RTL_ISLANDS=hier
run isl NVC_RTL_ISLANDS=hier NVC_SV_ENGINE=islands
run fast NVC_SV_ENGINE=fast

for n in auto hier isl fast; do
   diff -u off.dump $n.dump
   diff -u off.out $n.out
done

grep -q 'final ps=02 pso=02 v=2 w=2 x=3 n=3 y=3' off.out
! grep -q 'not printed' off.out
for s in ps pso; do
   grep -q "^#5000000 vlog_finish_step1\.$s 00010" off.dump
done
grep -q '^#5000000 vlog_finish_step1\.x\[4:0\] 00011' off.dump
grep -q '^#5000000 vlog_finish_step1\.y\[4:0\] 00011' off.dump

# A process woken in the time step of $finish does not run, also when an
# island or the SV engine evaluates it, and the step ends before the
# non-blocking assignments; a continuous assignment woken there still runs
cat >vlog_finish_step1b.sv <<'EOS'
module vlog_finish_step1b;
  logic [4:0] v, n, q, c, d;
  wire [4:0] w = v + 1;
  wire [4:0] wq = q;
  always @(v) q = v + 10;
  always_comb c = w + 20;
  always @* d = v + 30;
  initial begin v = 1; n = 1; #5 v = 2; n <= 3; $finish; end
  final $display("final v=%0d n=%0d q=%0d w=%0d wq=%0d c=%0d d=%0d",
                 v, n, q, w, wq, c, d);
endmodule
EOS

runb() {
   name=$1; shift
   env "$@" nvc -a vlog_finish_step1b.sv -e vlog_finish_step1b \
       -r --wave=$name.fst >$name.out 2>&1
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort > $name.dump
}

runb boff NVC_RTL_ISLANDS=off
runb bauto
runb bisl NVC_RTL_ISLANDS=hier NVC_SV_ENGINE=islands
runb bfast NVC_SV_ENGINE=fast
for n in bauto bisl bfast; do
   diff -u boff.dump $n.dump
   diff -u boff.out $n.out
done
grep -q 'final v=2 n=1 q=11 w=3 wq=11 c=22 d=31' boff.out
