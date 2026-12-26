#!/bin/sh
set -xe

# Regression & stress test for SDF / svsim timing checks, notifiers & pulses:
# 1. t=0 init timing checks (m->tcheckq) and t=0 z->x path settling.
# 2. reschedq notifier propagation into BOTH downstream svsim cells AND
#    behavioral monitors in the same timestep.
# 3. Shared net fanning out to multiple timing-check terminals / cells
#    (guards against duplicate input watch attachment before svsim_attach_kernel).
# 4. Inertial pulse rejection (narrow glitch rejected vs wide pulse passed).
# Verified bit-exact across --rtl-islands=off, default, --sv-engine=fast
# (T=1 and T=4 forced SVSIM-MT).

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_NO_TCHECK_ADOPT

cat > sdf_stress.sv <<'EOF'
`timescale 1ps/1ps

module buf_cell (input wire a, output wire y);
  assign y = a;
  specify
    (a => y) = (200, 200);
  endspecify
endmodule

module dff_ntf_cell (
  input  wire c,
  input  wire d,
  output reg  q,
  output wire ntf_y
);
  reg ntf = 1'b0;
  assign ntf_y = ntf;
  always @(posedge c)
    q <= d;
  specify
    (posedge c => (q : d)) = (100, 100);
    $setuphold(posedge c, d, 0, 0, ntf);
  endspecify
endmodule

module sdf_svsim_stress1;
  reg c = 1'b0;
  reg d = 1'b0;
  reg pulse_in = 1'b0;
  wire p_out;
  wire q0, q1, n0, n1;
  wire n_comb, n_buf;

  // Pulse rejection test cell (IOPATH = 200ps)
  buf_cell u_pbuf (.a(pulse_in), .y(p_out));

  // Shared c and d feeding TWO timing-check cells (duplicate watch guard)
  dff_ntf_cell u_ff0 (.c(c), .d(d), .q(q0), .ntf_y(n0));
  dff_ntf_cell u_ff1 (.c(c), .d(d), .q(q1), .ntf_y(n1));

  // Notifier feeds downstream continuous assign + svsim cell + monitor
  assign n_comb = n0 ^ n1;
  buf_cell u_nbuf (.a(n0), .y(n_buf));

  always @(p_out)  $display("POUT %0t=%b", $time, p_out);
  always @(n0)     $display("N0 %0t=%b", $time, n0);
  always @(n1)     $display("N1 %0t=%b", $time, n1);
  always @(n_comb) $display("NCOMB %0t=%b", $time, n_comb);
  always @(n_buf)  $display("NBUF %0t=%b", $time, n_buf);

  initial begin
    // Test 1: Narrow 50ps glitch (< 200ps IOPATH) -> must be rejected
    #500  pulse_in = 1'b1;
    #50   pulse_in = 1'b0;
    // Test 2: Wide 300ps pulse (> 200ps IOPATH) -> must propagate
    #450  pulse_in = 1'b1;
    #300  pulse_in = 1'b0;

    // Test 3: Hold violation on BOTH u_ff0 (limit 400ps) and u_ff1 (limit 250ps)
    #700  c = 1'b1;       // t=2000
    #150  d = 1'b1;       // t=2150 -> violates both u_ff0 (400) and u_ff1 (250)
    #300  c = 1'b0;       // t=2450
    #300  d = 1'b0;       // t=2750
    #250  c = 1'b1;       // t=3000
    #300  d = 1'b1;       // t=3300 -> violates ONLY u_ff0 (400), NOT u_ff1 (250)
    #500  $finish;
  end
endmodule
EOF

cat > sdf_stress.sdf <<'EOF'
(DELAYFILE
  (SDFVERSION "3.0")
  (TIMESCALE 1ps)
  (CELL
    (CELLTYPE "buf_cell")
    (INSTANCE u_pbuf)
    (DELAY (ABSOLUTE (IOPATH a y (200) (200))))
  )
  (CELL
    (CELLTYPE "buf_cell")
    (INSTANCE u_nbuf)
    (DELAY (ABSOLUTE (IOPATH a y (100) (100))))
  )
  (CELL
    (CELLTYPE "dff_ntf_cell")
    (INSTANCE u_ff0)
    (DELAY (ABSOLUTE (IOPATH (posedge c) q (100) (100))))
    (TIMINGCHECK (SETUPHOLD d (posedge c) (100) (400)))
  )
  (CELL
    (CELLTYPE "dff_ntf_cell")
    (INSTANCE u_ff1)
    (DELAY (ABSOLUTE (IOPATH (posedge c) q (100) (100))))
    (TIMINGCHECK (SETUPHOLD d (posedge c) (100) (250)))
  )
)
EOF

run_one() {
  local tag=$1; shift
  mkdir -p d_$tag
  (cd d_$tag
   nvc -a --relaxed ../sdf_stress.sv
   nvc -e --sdf=../sdf_stress.sdf "$@" sdf_svsim_stress1
   nvc -r --exit-severity=failure sdf_svsim_stress1 >../$tag.raw 2>&1
  )
  grep -E '^(POUT|N0|N1|NCOMB|NBUF) ' $tag.raw | sort >$tag.txt
}

run_one ref  --rtl-islands=off
run_one def
run_one fast --sv-engine=fast

# Also test T=4 forced SVSIM-MT
(cd d_fast
 NVC_SVSIM_MT_FORCE=1 nvc --threads=4 -r --exit-severity=failure sdf_svsim_stress1 >../fast_t4.raw 2>&1
)
grep -E '^(POUT|N0|N1|NCOMB|NBUF) ' fast_t4.raw | sort >fast_t4.txt

diff -u ref.txt def.txt
diff -u ref.txt fast.txt
diff -u ref.txt fast_t4.txt

# Verify narrow glitch was rejected (no POUT at ~700ps), wide pulse propagated at 1200ps
! grep -q '^POUT 700=1$' ref.txt
grep -q '^POUT 1200=1$' ref.txt
# Verify both notifiers fired at 2150 and only N0 fired at 3300 (making NCOMB=1 at 3300)
grep -q '^N0 2150=1$' ref.txt
grep -q '^N1 2150=1$' ref.txt
grep -q '^N0 3300=0$' ref.txt
grep -q '^NCOMB 3300=1$' ref.txt
grep -q '^NBUF 2250=1$' ref.txt
