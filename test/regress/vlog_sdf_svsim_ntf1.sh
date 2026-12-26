set -xe

# Regression test: when all timing checks are hosted natively by svsim
# (postponedq is empty), a timing check violation toggling its notifier
# wakes a downstream continuous assignment (reschedq) that feeds back into
# svsim / monitors.  The reschedq task must be drained in the same time step
# rather than deferred to the next simulation event.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_NO_TCHECK_ADOPT

cat >ntf_cell.sv <<'EOF2'
`timescale 1ps/1ps

module dff_tchk (output reg q, output [1:0] v, input c, input d);
  reg n0 = 1'b0, n1 = 1'b0;
  assign v = {n1, n0};
  always @(posedge c)
    q <= d;
  specify
    (posedge c => (q : d)) = (50, 50);
    $hold(posedge c, d, 0, n0);
    $setuphold(posedge c, d, 0, 0, n1);
  endspecify
endmodule

module top;
  reg c = 1'b0, d = 1'b0;
  wire q;
  wire [1:0] v;
  wire out0, out1;

  dff_tchk u0 (.q(q), .v(v), .c(c), .d(d));
  assign out0 = v[0];
  assign out1 = v[1];

  always @(out0) $display("MON %0d out0=%b", $time, out0);
  always @(out1) $display("MON %0d out1=%b", $time, out1);

  initial begin
    #1000 c = 1'b1;
    #200  d = 1'b1;   // hold violation at 1200ps (limit 400ps from SDF)
    #100  c = 1'b0;   // next unrelated event at 1300ps
    #500  $finish;
  end
endmodule
EOF2

cat >ntf_cell.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0")
  (TIMESCALE 1ps)
  (CELL
    (CELLTYPE "dff_tchk")
    (INSTANCE u0)
    (TIMINGCHECK
      (HOLD d (posedge c) (400))
      (SETUPHOLD d (posedge c) (0) (400))
    )
  )
)
EOF2

run_one() {
  local tag=$1; shift
  nvc --work=w$tag -a --relaxed ntf_cell.sv
  nvc --work=w$tag -e "$@" top
  nvc --work=w$tag -r --exit-severity=failure top >$tag.raw 2>&1
  grep -E '^MON ' $tag.raw | sort >$tag.txt
}

run_one ref  --sdf=ntf_cell.sdf --rtl-islands=off
run_one def  --sdf=ntf_cell.sdf
run_one fast --sdf=ntf_cell.sdf --sv-engine=fast

diff -u ref.txt def.txt
diff -u ref.txt fast.txt

grep -q '^MON 1200 out0=1$' fast.txt
grep -q '^MON 1200 out1=1$' fast.txt
