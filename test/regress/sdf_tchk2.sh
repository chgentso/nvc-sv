set -xe

# SCOND and CCOND of an SDF timing check are compared with the &&&
# condition of the events of the first and of the second port, after
# normalising parentheses and white space.  A check without that condition
# is not annotated; an SDF check without SCOND and CCOND annotates all the
# checks on its ports, conditional ones too (IEEE 1800-2017 32.4.2).

cat >tchk2.v <<'EOF2'
module tcell (output q, input d, input clk, en, dm);
  reg r;
  assign q = r;
  always @(posedge clk) r <= d;
  specify
    $setuphold(posedge clk &&& en, d, 1, 1);         // 0
    $setuphold(posedge clk &&& !en, d, 1, 1);        // 1
    $setuphold(posedge clk, d, 1, 1);                // 2
    $setuphold(posedge clk, d &&& dm, 1, 1);         // 3
    $setup(d &&& dm, posedge clk, 1);                // 4
    $hold(posedge clk &&& (en == 1'b0), d, 1);       // 5
  endspecify
endmodule

module tchk2;
  reg d = 0, clk = 0, en = 0, dm = 0;
  wire q;
  tcell u1 (.q(q), .d(d), .clk(clk), .en(en), .dm(dm));
endmodule
EOF2

cat >tchk2.sdf <<'EOF2'
(DELAYFILE
 (SDFVERSION "3.0")
 (TIMESCALE 1ns)
 (CELL (CELLTYPE "tcell")
  (INSTANCE u1)
  (TIMINGCHECK
   (SETUPHOLD d (posedge clk) (11) (12) (CCOND en))
   (SETUPHOLD d (posedge clk) (21) (22) (CCOND en == 1'b0))
   (SETUPHOLD d (posedge clk) (31) (32) (SCOND dm))
   (SETUPHOLD d (posedge clk) (41) (42))
   (SETUPHOLD d (posedge clk) (51) (52) (SCOND dm) (CCOND en))
  )
 )
)
EOF2

# CCOND en reaches check 0, CCOND en == 1'b0 checks 1 and 5 (en == 0 is
# !en), SCOND dm checks 3 and 4, the unconditional entry all of them.  SCOND dm with CCOND en matches nothing.
cat >gold.txt <<'EOF2'
I W.tchk2.u1
T 0 A 11000000 12000000
T 1 A 21000000 22000000
T 5 A 22000000
T 3 A 31000000 32000000
T 4 A 31000000
T 0 A 41000000 42000000
T 1 A 41000000 42000000
T 2 A 41000000 42000000
T 3 A 41000000 42000000
T 4 A 41000000
T 5 A 42000000
EOF2

cat >gold.log <<'EOF2'
warning: no timing check in instance W.tchk2.u1 has the condition of the SDF check on d and clk
SDF: annotated 4 of 5 records, 1 warning
  condition mismatch: 1
EOF2

nvc --work=w -a tchk2.v
nvc --work=w -e --sdf=tchk2.sdf --sdf-log=tchk2.log --dump-sdf-records \
    tchk2 >out.txt 2>err.txt
diff -u gold.txt out.txt
diff -u gold.log tchk2.log
grep -F 'annotated 4 of 5 records, 1 warning' err.txt

# --sdf-strict makes the condition mismatch an error
nvc --work=w -e --sdf=tchk2.sdf --sdf-strict tchk2 2>strict.txt && exit 1
grep -F 'has the condition of the SDF check on d and clk' strict.txt
