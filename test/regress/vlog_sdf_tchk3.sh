set -xe

# An SDF SETUPHOLD that makes a limit negative at elaboration, where the
# Verilog source has positive limits: the delayed clock and data signals the
# source names take their delays from the annotated values of each instance
# and the check runs on them (IEEE 1800-2017 31.9.1-31.9.3, 32.4.2).  u1 is
# annotated with setup -2 and hold 5 (window (2, 5) after the clock edge, the
# delayed clock 2 late) and u2 is not.  The same in all three SV engines.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.sv <<'EOF2'
`timescale 1ns/1ps

module tcell (input d, clk);
  reg ntf = 0;
  wire clk_d, d_d;
  always @(ntf) $display("ntf %0d %m", $realtime * 1000);
  specify
    $setuphold(posedge clk, d, 1, 1, ntf, , , clk_d, d_d);
  endspecify
endmodule

module top;
  reg d = 0, clk = 0;
  tcell u1 (d, clk);
  tcell u2 (d, clk);

  task at(input real t);
    #(t - $realtime);
  endtask

  // The clock edge is at 20 + 100 k and the data changes at an offset
  task scenario(input integer k, input real off);
    begin
      at(100.0 * k + 20.0);  clk = 1;
      at(100.0 * k + 20.0 + off); d = ~d;
      at(100.0 * k + 60.0);  clk = 0;
    end
  endtask

  initial begin
    scenario(0, 3.0);    // in the window: reported when the data arrives
    scenario(1, 2.0);    // the start of the window, exclusive
    scenario(2, 5.0);    // the end of the window, exclusive
    scenario(3, 4.0);    // in the window
    scenario(4, 0.5);    // before the window: not a violation
    at(900.0);
    $finish;
  end
endmodule
EOF2

cat >tc.sdf <<'EOF2'
(DELAYFILE (SDFVERSION "3.0") (TIMESCALE 1ns)
 (CELL (CELLTYPE "tcell") (INSTANCE u1) (TIMINGCHECK
   (SETUPHOLD d (posedge clk) (-2) (5)))))
EOF2

run_one() {
  local tag=$1; shift
  nvc --work=w$tag -a tc.sv
  nvc --work=w$tag -e "$@" top
  nvc --work=w$tag -r top >$tag.raw 2>&1 || true
  grep -E '^ntf ' $tag.raw >$tag.txt
}

run_one ref --sdf=tc.sdf --rtl-islands=off
run_one def --sdf=tc.sdf
run_one fast --sdf=tc.sdf --sv-engine=fast
diff -u ref.txt def.txt
diff -u ref.txt fast.txt

# Offset 3 reports at 323 and offset 4 at 324, only for u1; the data change
# 0.5 after the edge is in the window (-1, 1) of u2 which is not annotated.
# Without SDF both cells have that window and only that change is in it
cat >gold.txt <<'EOF2'
ntf 23000 top.u1
ntf 324000 top.u1
ntf 420500 top.u2
EOF2
diff -u gold.txt ref.txt

run_one nosdf
cat >gold2.txt <<'EOF2'
ntf 420500 top.u1
ntf 420500 top.u2
EOF2
diff -u gold2.txt nosdf.txt
