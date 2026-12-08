set -xe

# SCOND and CCOND of an SDF timing check are compared, after normalising
# parentheses and white space, with the timestamp_condition and the
# timecheck_condition of $setuphold and $recrem and with the &&& condition
# of the timestamp event and of the timecheck event of the other checks
# (IEEE 1800-2017 31.9.2, 32.4.2).  A check without that condition is not
# annotated; an SDF check without SCOND and CCOND annotates all the checks
# on its ports, conditional ones too.

cat >tchk2.v <<'EOF2'
module tcell (output q, input d, input clk, en, dm);
  reg r;
  assign q = r;
  always @(posedge clk) r <= d;
  specify
    $setuphold(posedge clk, d, 1, 1, , , en);          // 0
    $setuphold(posedge clk, d, 1, 1, , , en == 1'b0);  // 1
    $setuphold(posedge clk, d, 1, 1, , dm);            // 2
    $setuphold(posedge clk, d, 1, 1, , dm, en);        // 3
    $setuphold(posedge clk, d, 1, 1);                  // 4
    $setup(d &&& dm, posedge clk, 1);                  // 5
    $hold(posedge clk &&& en, d, 1);                   // 6
    $setuphold(posedge clk &&& en, d, 1, 1);           // 7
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
   (SETUPHOLD d (posedge clk) (41) (42) (SCOND dm) (CCOND en))
   (SETUPHOLD d (posedge clk) (51) (52) (SCOND en))
   (SETUPHOLD d (posedge clk) (61) (62) (SCOND !dm))
   (SETUPHOLD d (posedge clk) (71) (72))
  )
 )
)
EOF2

# CCOND en reaches 0 and 3 (the timecheck_condition), CCOND en == 1'b0
# only 1, SCOND dm checks 2 and 3 and the $setup of check 5 whose timestamp
# event is d &&& dm, SCOND dm with CCOND en only 3, SCOND en the $hold of
# check 6 whose timestamp event is posedge clk &&& en (not check 7: its
# &&& condition is on the event and it has no timestamp_condition), SCOND
# !dm nothing, and the unconditional entry all of them
cat >gold.txt <<'EOF2'
I W.tchk2.u1
T 0 A 11000000 12000000
T 3 A 11000000 12000000
T 1 A 21000000 22000000
T 2 A 31000000 32000000
T 3 A 31000000 32000000
T 5 A 31000000
T 3 A 41000000 42000000
T 6 A 52000000
T 0 A 71000000 72000000
T 1 A 71000000 72000000
T 2 A 71000000 72000000
T 3 A 71000000 72000000
T 4 A 71000000 72000000
T 5 A 71000000
T 6 A 72000000
T 7 A 71000000 72000000
EOF2

cat >gold.log <<'EOF2'
warning: no timing check in instance W.tchk2.u1 has the condition of the SDF check on d and clk
SDF: annotated 6 of 7 records, 1 warning
  condition mismatch: 1
EOF2

nvc --work=w -a tchk2.v
nvc --work=w -e --sdf=tchk2.sdf --sdf-log=tchk2.log --dump-sdf-records \
    tchk2 >out.txt 2>err.txt
diff -u gold.txt out.txt
diff -u gold.log tchk2.log
grep -F 'annotated 6 of 7 records, 1 warning' err.txt

# --sdf-strict makes the condition mismatch an error
nvc --work=w -e --sdf=tchk2.sdf --sdf-strict tchk2 2>strict.txt && exit 1
grep -F 'has the condition of the SDF check on d and clk' strict.txt
