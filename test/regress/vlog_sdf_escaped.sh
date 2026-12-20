set -xe

# Verify SDF and elaboration/runtime keep escaped '.' and '\' in instance
# and port names distinct from hierarchy separators (both '.' and '/' dividers),
# and that a missing escaped instance does not match a nested hierarchy path.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >design.sv <<'EOF2'
`timescale 1ps/1ps

module drv (input a, output \z.p );
  assign \z.p = a;
endmodule

module rcv (input \a.p , output z);
  assign z = \a.p ;
endmodule

module dcell (input a, output z);
  buf (z, a);
  specify
    (a => z) = (1, 1);
  endspecify
endmodule

module nest_d (input a, output z);
  dcell b (a, z);
endmodule

module nest_r (input a, output z);
  wire w;
  drv d (a, w);
  rcv b (w, z);
endmodule

module top;
  reg sig = 0;
  wire w, dl, dh, rl, rh, dm;
  integer t_dl = 0, t_dh = 0, t_rl = 0, t_rh = 0, t_dm = 0;

  dcell  \a.b (sig, dl);
  nest_d a    (sig, dh);
  nest_d m    (sig, dm);

  drv    \d.c (sig, w);
  rcv    \r.b (w, rl);
  nest_r r    (w, rh);

  always @(dl) if ($time > 50 && dl === 1'b1) t_dl = $time;
  always @(dh) if ($time > 50 && dh === 1'b1) t_dh = $time;
  always @(rl) if ($time > 50 && rl === 1'b1) t_rl = $time;
  always @(rh) if ($time > 50 && rh === 1'b1) t_rh = $time;
  always @(dm) if ($time > 50 && dm === 1'b1) t_dm = $time;

  initial begin
    #100 sig = 1;
    #50;
    if (t_dl != 103 || t_dh != 111 || t_rl != 104 || t_rh != 112 || t_dm != 101)
      $fatal(1, "FAIL dl=%0d dh=%0d rl=%0d rh=%0d dm=%0d",
             t_dl, t_dh, t_rl, t_rh, t_dm);
    $display("PASS");
    $finish(0);
  end
endmodule
EOF2

cat >dot.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER .) (TIMESCALE 1ps)
  (CELL (CELLTYPE "dcell") (INSTANCE a\.b)
    (DELAY (ABSOLUTE (IOPATH a z (3) (5)))))
  (CELL (CELLTYPE "dcell") (INSTANCE a.b)
    (DELAY (ABSOLUTE (IOPATH a z (11) (13)))))
  (CELL (CELLTYPE "dcell") (INSTANCE m\.b)
    (DELAY (ABSOLUTE (IOPATH a z (17) (19)))))
  (CELL (CELLTYPE "top") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT d\.c.z\.p r\.b.a\.p (4) (6))
      (INTERCONNECT r.d.z\.p r.b.a\.p (12) (14))
    )))
)
EOF2

cat >slash.sdf <<'EOF2'
(DELAYFILE
  (SDFVERSION "3.0") (DESIGN "top") (DIVIDER /) (TIMESCALE 1ps)
  (CELL (CELLTYPE "dcell") (INSTANCE a\.b)
    (DELAY (ABSOLUTE (IOPATH a z (3) (5)))))
  (CELL (CELLTYPE "dcell") (INSTANCE a/b)
    (DELAY (ABSOLUTE (IOPATH a z (11) (13)))))
  (CELL (CELLTYPE "dcell") (INSTANCE m\.b)
    (DELAY (ABSOLUTE (IOPATH a z (17) (19)))))
  (CELL (CELLTYPE "top") (INSTANCE)
    (DELAY (ABSOLUTE
      (INTERCONNECT d\.c/z\.p r\.b/a\.p (4) (6))
      (INTERCONNECT r/d/z\.p r/b/a\.p (12) (14))
    )))
)
EOF2

nvc -a design.sv

for sdf in dot.sdf slash.sdf; do
  nvc -e --sdf=$sdf top 2>elab.err
  grep -Fq 'instance top.m\.b in the SDF file is not in the design' elab.err
  nvc -r top | grep -qx 'PASS'

  nvc --rtl-islands=off -e --sdf=$sdf top
  nvc --rtl-islands=off -r top | grep -qx 'PASS'

  nvc --sv-engine=fast -e --sdf=$sdf top
  nvc --sv-engine=fast -r top | grep -qx 'PASS'

  nvc --sv-engine=core -e --sdf=$sdf top
  nvc --sv-engine=core -r top | grep -qx 'PASS'
done
