set -xe

# SCOND and CCOND of an SDF timing check annotate only the checks whose
# timestamp_condition (SCOND) or timecheck_condition (CCOND) is the same
# expression, a check without conditions in the SDF file annotates every
# check on the ports (IEEE 1800-2017 31.9.2, 32.4.2).  The same violations
# in all three SV engines.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.sv <<'EOF2'
`timescale 1ns/1ps

module tcell (input d, clk, en, dm, output [3:0] n);
  reg n0 = 0, n1 = 0, n2 = 0, n3 = 0;
  assign n = {n3, n2, n1, n0};
  specify
    $setuphold(posedge clk, d, 1, 1, n0, , en);
    $setuphold(posedge clk, d, 1, 1, n1, , !en);
    $setuphold(posedge clk, d, 1, 1, n2, dm);
    $setuphold(posedge clk, d, 1, 1, n3);
  endspecify
endmodule

module top;
  reg d = 0, clk = 0, en = 1, dm = 0;
  wire [3:0] n;
  tcell u1 (.d(d), .clk(clk), .en(en), .dm(dm), .n(n));

  always @(n) $display("%0t n=%b", $time, n);

  // Data change 3 ns before the clock edge: a setup violation when the
  // setup limit is more than 3
  task pulse(input e, input m);
    begin
      en = e; dm = m;
      #7 d = ~d;
      #3 clk = 1;
      #5 clk = 0;
      #5;
    end
  endtask

  initial begin
    #10;
    pulse(1, 0);
    pulse(0, 0);
    pulse(1, 1);
    pulse(0, 1);
    $finish;
  end
endmodule
EOF2

run_one() {
  local tag=$1 sdf=$2; shift 2
  nvc --work=w$tag -a tc.sv
  nvc --work=w$tag -e "$@" --sdf=$sdf top
  nvc --work=w$tag -r top >$tag.raw 2>&1 || true
  grep -E '^[0-9]+ n=' $tag.raw >$tag.txt
}

check() {
  local sdf=$1 gold=$2
  run_one ref $sdf --rtl-islands=off
  run_one def $sdf
  run_one fast $sdf --sv-engine=fast
  diff -u ref.txt def.txt
  diff -u ref.txt fast.txt
  diff -u $gold ref.txt
}

# SCOND/CCOND: only check 0 gets limit 5 (CCOND en)
cat >ccond.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (TIMESCALE 1ns)
 (CELL (CELLTYPE "tcell") (INSTANCE u1) (TIMINGCHECK
   (SETUPHOLD d (posedge clk) (5) (1) (CCOND en)))))
EOF2
# SCOND dm: only check 2 (the timestamp is the data change)
cat >scond.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (TIMESCALE 1ns)
 (CELL (CELLTYPE "tcell") (INSTANCE u1) (TIMINGCHECK
   (SETUPHOLD d (posedge clk) (5) (1) (SCOND dm)))))
EOF2
# No condition: every check on the ports
cat >plain.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (TIMESCALE 1ns)
 (CELL (CELLTYPE "tcell") (INSTANCE u1) (TIMINGCHECK
   (SETUPHOLD d (posedge clk) (5) (1)))))
EOF2

# One bit of n toggles for each violation of the check that has it: with
# CCOND en only the first check (en) violates, in the two cycles with en=1
cat >ccond.gold <<'EOF2'
0 n=0000
20000 n=0001
60000 n=0000
EOF2
check ccond.sdf ccond.gold

# SCOND dm: only the check with timestamp condition dm, with dm=1
cat >scond.gold <<'EOF2'
0 n=0000
60000 n=0100
80000 n=0000
EOF2
check scond.sdf scond.gold

# No conditions: every check on the ports violates, the conditional ones too
cat >plain.gold <<'EOF2'
0 n=0000
20000 n=1001
40000 n=0011
60000 n=1110
80000 n=0000
EOF2
check plain.sdf plain.gold
