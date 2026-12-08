set -xe

# Conditions and edges on the ports of an SDF timing check must match the
# &&& condition and the edge of the Verilog check, an SDF check without
# them matches every corresponding check (IEEE 1800-2017 32.4.2).  u1 is the
# first example of the clause, u2 the second, u3 the third, which annotates
# nothing and is reported as a condition mismatch; u4 to u6 name the
# condition and the edge of the other checks.

cat >t3.v <<'EOF2'
module mcell (input data, clk, mode);
  reg ntfr;
  specify
    $setuphold (posedge clk &&& mode, data, 1, 1, ntfr);   // 0
    $setuphold (negedge clk &&& !mode, data, 1, 1, ntfr);  // 1
    $setuphold (edge clk, data, 1, 1, ntfr);               // 2
  endspecify
endmodule

module t3;
  reg d, c, m;
  mcell u1 (d, c, m);
  mcell u2 (d, c, m);
  mcell u3 (d, c, m);
  mcell u4 (d, c, m);
  mcell u5 (d, c, m);
  mcell u6 (d, c, m);
endmodule
EOF2

cat >t3.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (TIMESCALE 1ns)
 (CELL (CELLTYPE "mcell")
  (INSTANCE u1)
  (TIMINGCHECK
   (SETUPHOLD data clk (3) (4))
  )
 )
 (CELL (CELLTYPE "mcell")
  (INSTANCE u2)
  (TIMINGCHECK
   (SETUPHOLD data (posedge clk) (3) (4))
  )
 )
 (CELL (CELLTYPE "mcell")
  (INSTANCE u3)
  (TIMINGCHECK
   (SETUPHOLD data (COND !mode (posedge clk)) (3) (4))
  )
 )
 (CELL (CELLTYPE "mcell")
  (INSTANCE u4)
  (TIMINGCHECK
   (SETUPHOLD data (COND mode (posedge clk)) (3) (4))
  )
 )
 (CELL (CELLTYPE "mcell")
  (INSTANCE u5)
  (TIMINGCHECK
   (SETUPHOLD data (negedge clk) (3) (4))
  )
 )
 (CELL (CELLTYPE "mcell")
  (INSTANCE u6)
  (TIMINGCHECK
   (SETUPHOLD data (COND !mode (negedge clk)) (3) (4))
  )
 )
)
EOF2

# Checks: 0 is posedge clk &&& mode, 1 is negedge clk &&& !mode, 2 is
# edge clk.  A posedge on the SDF port does not annotate edge clk
cat >gold.txt <<'EOF2'
I W.t3.u1
T 0 A 3000000 4000000
T 1 A 3000000 4000000
T 2 A 3000000 4000000
I W.t3.u2
T 0 A 3000000 4000000
I W.t3.u4
T 0 A 3000000 4000000
I W.t3.u5
T 1 A 3000000 4000000
I W.t3.u6
T 1 A 3000000 4000000
EOF2

cat >gold.log <<'EOF2'
warning: no timing check in instance W.t3.u3 has the condition of the SDF check on data and clk
SDF: annotated 5 of 6 records, 1 warning
  condition mismatch: 1
EOF2

nvc --work=w -a t3.v
nvc --work=w -e --sdf=t3.sdf --sdf-log=t3.log --dump-sdf-records t3 \
    >out.txt 2>err.txt
diff -u gold.txt out.txt
diff -u gold.log t3.log
