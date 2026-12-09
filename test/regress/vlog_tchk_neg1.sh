set -xe

# Negative-limit checks run at the time of the delayed signals (IEEE
# 1800-2017 31.9.1-31.9.3).  The scan flop of the 31.9.2 example: the
# conditions are functions of the delayed signals and are read when the
# delayed events occur, and each notifier toggles at the delayed detection
# time.  The solved delays are dCP 10, dD 0, dTI 20 and dTE 2 (the standard
# lists them with one precision unit added).  The windows after the edge of
# CP at B + 500 are D (10, 20) in the check with a negative setup limit,
# TI (-20, -10) and TE (4, 8).  Each scenario takes 1000 ns.  The module sf2
# has conditions with too many terms for the table-driven check, so it lowers
# the D and TI checks as processes: the log is the same.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.v <<'EOF2'
`timescale 1ns/1ps

module sf1 (input CP, D, TE, TI);
  reg n1 = 0, n2 = 0, n3 = 0;
  wire dCP, dD, dTI, dTE;
  assign TE_cond_D = (dTE !== 1'b1);
  assign TE_cond_TI = (dTE !== 1'b0);
  assign DXTI_cond = (dTI !== dD);
  always @(n1) $display("n1 %0d %m", $realtime * 1000);
  always @(n2) $display("n2 %0d %m", $realtime * 1000);
  always @(n3) $display("n3 %0d %m", $realtime * 1000);
  specify
    $setuphold(posedge CP, D, -10, 20, n1, , TE_cond_D, dCP, dD);
    $setuphold(posedge CP, TI, 20, -10, n2, , TE_cond_TI, dCP, dTI);
    $setuphold(posedge CP, TE, -4, 8, n3, , DXTI_cond, dCP, dTE);
  endspecify
endmodule

module sf2 (input CP, D, TE, TI);
  reg n1 = 0, n2 = 0, n3 = 0;
  reg z1 = 0, z2 = 0, z3 = 0, z4 = 0, z5 = 0, z6 = 0;
  wire dCP, dD, dTI, dTE;
  assign DXTI_cond = (dTI !== dD);
  always @(n1) $display("n1 %0d %m", $realtime * 1000);
  always @(n2) $display("n2 %0d %m", $realtime * 1000);
  always @(n3) $display("n3 %0d %m", $realtime * 1000);
  specify
    $setuphold(posedge CP, D, -10, 20, n1, ,
               (dTE !== 1'b1) | z1 | z2 | z3 | z4 | z5 | z6, dCP, dD);
    $setuphold(posedge CP, TI, 20, -10, n2, ,
               (dTE !== 1'b0) | z1 | z2 | z3 | z4 | z5 | z6, dCP, dTI);
    $setuphold(posedge CP, TE, -4, 8, n3, , DXTI_cond, dCP, dTE);
  endspecify
endmodule

module tchk;
  reg cp = 0, d = 0, te = 0, ti = 0;
  sf1 i1 (cp, d, te, ti);
  sf2 i2 (cp, d, te, ti);

  task at(input real t);
    #(t - $realtime);
  endtask

  initial begin
    // 0: TI changes at 485 and TE rises at 503.  dTE is 1 from 505, so the
    // condition of the TI check holds when the delayed clock edge comes at
    // 510: the violation is reported there (the undelayed clock edge at 500
    // would read the condition as false)
    at(100);  d = 0; te = 0; ti = 0;
    at(485);  ti = 1;
    at(500);  cp = 1;
    at(503);  te = 1;
    at(600);  cp = 0;

    // 1: TE is 1 and falls at 505, dTE falls at 507.  The delayed clock edge
    // at 510 reads the condition of the TI check as false so there is no
    // report (read at the undelayed edge at 500 it would be true).  The TE
    // change is in the window (4, 8) but dTI = dD so DXTI_cond is false
    at(1100); d = 1; te = 1; ti = 0;
    at(1485); ti = 1;
    at(1500); cp = 1;
    at(1505); te = 0;
    at(1600); cp = 0;

    // 2: D changes at 2515 in its window (10, 20) at the same time as dTE
    // rises (te at 2513), so TE_cond_D, a function of dTE, is false when the
    // delayed D event is evaluated: no report
    at(2100); d = 0; te = 0; ti = 0;
    at(2500); cp = 1;
    at(2513); te = 1;
    at(2515); d = 1;
    at(2600); cp = 0;

    // 3: the same without the TE change: reported at 3515
    at(3100); d = 0; te = 0; ti = 0;
    at(3500); cp = 1;
    at(3515); d = 1;
    at(3600); cp = 0;

    // 4, 5: D at the ends of the window (10, 20), exclusive: no report
    at(4100); d = 0;
    at(4500); cp = 1;
    at(4510); d = 1;
    at(4600); cp = 0;
    at(5100); d = 0;
    at(5500); cp = 1;
    at(5520); d = 1;
    at(5600); cp = 0;

    // 6, 7: one unit inside the window
    at(6100); d = 0;
    at(6500); cp = 1;
    at(6511); d = 1;
    at(6600); cp = 0;
    at(7100); d = 0;
    at(7500); cp = 1;
    at(7519); d = 1;
    at(7600); cp = 0;
    $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^n[0-9] ' $tag.raw | LC_ALL=C sort > $tag.sum
}

nvc --work=wd -a tc.v -e tchk
nvc --work=wo -a tc.v -e --rtl-islands=off tchk
nvc --work=wf -a tc.v -e --sv-engine=fast tchk
run d nvc --work=wd -r tchk
run o nvc --work=wo -r tchk
run f nvc --work=wf -r tchk
diff -u o.sum d.sum
diff -u o.sum f.sum

cat >gold.sum <<'EOF2'
n1 3515000 tchk.i1
n1 3515000 tchk.i2
n1 6511000 tchk.i1
n1 6511000 tchk.i2
n1 7519000 tchk.i1
n1 7519000 tchk.i2
n2 510000 tchk.i1
n2 510000 tchk.i2
EOF2
diff -u gold.sum o.sum
