set -xe

# The timestamp_condition and timecheck_condition of $setuphold and $recrem
# (IEEE 1800-2017 31.9.2) belong to the event that occurs first and to the
# one that occurs second.  An event is only a timestamp while its condition
# holds, a check is only made when the condition of the timecheck event
# holds, and both must hold for simultaneous events.  The conditions flip
# between the two events of most scenarios so that each is only read at its
# own event.  u1: timestamp condition, u2: timecheck condition, u3: both,
# u4: negative setup limit, u5: negative hold limit, u6: $recrem.  The same
# notifier toggles in every engine.  With a negative limit the check runs on
# the delayed signals, so a condition is read at the time of the delayed
# event (31.9.2): the clock is delayed by 0.2 in u4 and the data by 0.2 in
# u5.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.v <<'EOF2'
`timescale 1ns/1ps

module u1 (input C, D, TS, TC);
  reg ntf = 0;
  always @(ntf) $display("%0d %m", $realtime * 1000);
  specify
    $setuphold(posedge C, D, 0.5, 0.3, ntf, TS);
  endspecify
endmodule

module u2 (input C, D, TS, TC);
  reg ntf = 0;
  always @(ntf) $display("%0d %m", $realtime * 1000);
  specify
    $setuphold(posedge C, D, 0.5, 0.3, ntf, , TC);
  endspecify
endmodule

module u3 (input C, D, TS, TC);
  reg ntf = 0;
  always @(ntf) $display("%0d %m", $realtime * 1000);
  specify
    $setuphold(posedge C, D, 0.5, 0.3, ntf, TS, TC);
  endspecify
endmodule

// Window (0.2, 0.6) after the clock edge: the delayed clock C_d is 0.2 late
module u4 (input C, D, TS, TC);
  reg ntf = 0;
  wire C_d, D_d;
  always @(ntf) $display("%0d %m", $realtime * 1000);
  specify
    $setuphold(posedge C, D, -0.2, 0.6, ntf, TS, TC, C_d, D_d);
  endspecify
endmodule

// Window (-0.6, -0.2) before the clock edge: the delayed data D_d is 0.2 late
module u5 (input C, D, TS, TC);
  reg ntf = 0;
  wire C_d, D_d;
  always @(ntf) $display("%0d %m", $realtime * 1000);
  specify
    $setuphold(posedge C, D, 0.6, -0.2, ntf, TS, TC, C_d, D_d);
  endspecify
endmodule

// The release of the reset is D here
module u6 (input C, D, TS, TC);
  reg ntf = 0;
  always @(ntf) $display("%0d %m", $realtime * 1000);
  specify
    $recrem(posedge D, posedge C, 0.5, 0.3, ntf, TS, TC);
  endspecify
endmodule

module tchk;
  reg clk = 0, d = 0, dr = 0, ts = 0, tc = 0;
  u1 i1 (clk, d, ts, tc);
  u2 i2 (clk, d, ts, tc);
  u3 i3 (clk, d, ts, tc);
  u4 i4 (clk, d, ts, tc);
  u5 i5 (clk, d, ts, tc);
  u6 i6 (clk, dr, ts, tc);

  // Scenario i starts at 17 + 20 * i ns, the clock edge is 3 ns later.  The
  // conditions are a_ts and a_tc until tm after the edge and then b_ts and
  // b_tc, the data changes and the reset is released off after the edge.
  task scenario(input real off, tm, input integer a_ts, b_ts, a_tc, b_tc);
    begin
      ts = a_ts; tc = a_tc;
      fork
        #(3.0 + tm) begin ts = b_ts; tc = b_tc; end
        #3.0 clk = 1;
        #8.0 clk = 0;
        #(3.0 + off) begin d = ~d; dr = 1; end
        #(4.5 + off) dr = 0;
        #20.0;
      join
    end
  endtask

  initial begin
    #17.0;
    scenario(-0.4, -0.3, 0, 1, 1, 0);
    scenario(-0.4, -0.3, 0, 1, 0, 1);
    scenario(-0.4, -0.3, 1, 0, 1, 0);
    scenario(-0.4, -0.3, 1, 0, 0, 1);
    scenario(0.2, 0.1, 0, 1, 1, 0);
    scenario(0.2, 0.1, 0, 1, 0, 1);
    scenario(0.2, 0.1, 1, 0, 1, 0);
    scenario(0.2, 0.1, 1, 0, 0, 1);
    scenario(0, -0.1, 0, 0, 0, 0);
    scenario(0, -0.1, 0, 0, 1, 1);
    scenario(0, -0.1, 1, 1, 0, 0);
    scenario(0, -0.1, 1, 1, 1, 1);
    scenario(0.4, 0.3, 0, 1, 1, 0);
    scenario(0.4, 0.3, 0, 1, 0, 1);
    scenario(0.4, 0.3, 1, 0, 1, 0);
    scenario(0.4, 0.3, 1, 0, 0, 1);
    scenario(-0.4, -0.1, 0, 1, 1, 0);
    scenario(-0.4, -0.1, 0, 1, 0, 1);
    scenario(-0.4, -0.1, 1, 0, 1, 0);
    scenario(-0.4, -0.1, 1, 0, 0, 1);
    $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^[0-9]+ ' $tag.raw | sed -E 's/ tchk\.i/ u/' | LC_ALL=C sort -n -s > $tag.sum
}

nvc --work=wd -a tc.v -e tchk
nvc --work=wo -a tc.v -e --rtl-islands=off tchk
nvc --work=wf -a tc.v -e --sv-engine=fast tchk
run d nvc --work=wd -r tchk
run o nvc --work=wo -r tchk
run f nvc --work=wf -r tchk
diff -u o.sum d.sum
diff -u o.sum f.sum

# Violations in picoseconds with the cell: scenarios 0-3 have the data
# change first, 4-7 the clock edge, 8-11 both together, 12-15 the clock
# first by 0.4, 16-19 the data first by 0.4.  The conditions of u4 and u5 flip
# at tm after the edge, which is between the undelayed events but before both
# delayed ones in scenarios 1 and 3 of u5 (data' at -0.2 and clock at 0): u5
# sees (ts, tc) = (1, 1) in scenario 1 and (0, 1) in scenario 3 so it reports
# at 40000 and not at 80000.  In scenarios 4-7 of u4 the delayed clock
# coincides with the data change at +0.2, so both conditions must hold at
# +0.2: that is only so in scenario 5, where they flip to (1, 1) at +0.1, and
# u4 reports at 120200 and not at 160200 as the undelayed events gave.
cat >gold.sum <<'EOF2'
40000 u2
40000 u5
60000 u1
80000 u1
80000 u2
80000 u3
80000 u6
120200 u4
120200 u2
140200 u1
160200 u1
160200 u2
160200 u3
160200 u6
200000 u2
220000 u1
240000 u1
240000 u2
240000 u3
240000 u6
320400 u4
360000 u2
380000 u1
400000 u1
400000 u2
400000 u3
400000 u5
400000 u6
EOF2
diff -u gold.sum o.sum
