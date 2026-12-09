set -xe

# The notifier of a negative-limit check toggles when the delayed signals
# violate the adjusted limits (IEEE 1800-2017 31.9.3), so for a flop built on
# the delayed clock and data, Q is x after a violation and stays x until the
# next clean clock edge.  The checks give dCP 10, dD 0 and dTI 20.  TI
# changes 15 before the clock edge at 1500, inside the window (-20, -10):
# the delayed clock edge at 1510 clocks the new TI in and the violation is
# detected at the same time, so the notifier makes Q x after that.  (A check
# that toggled the notifier at 1500 would have the clean delayed clock edge
# overwrite the x.)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.v <<'EOF2'
`timescale 1ns/1ps

primitive udp_dff (q, d, clk, ntfr);
  output q; reg q;
  input d, clk, ntfr;
  table
    // d  clk    ntfr : q : q+
       0  (01)   ?    : ? : 0;
       1  (01)   ?    : ? : 1;
       ?  (?0)   ?    : ? : -;
       ?  (1x)   ?    : ? : -;
       *   ?     ?    : ? : -;
       ?   ?    (??)  : ? : x;
  endtable
endprimitive

module ff (output Q, input CP, D, TI);
  reg ntf = 0;
  wire dCP, dD, dTI;
  udp_dff u (Q, dTI, dCP, ntf);
  always @(ntf) $display("ntf %0d", $realtime * 1000);
  specify
    $setuphold(posedge CP, D, -10, 20, ntf, , , dCP, dD);
    $setuphold(posedge CP, TI, 20, -10, ntf, , , dCP, dTI);
  endspecify
endmodule

module tchk;
  reg cp = 0, d = 0, ti = 0;
  wire q;
  ff i (q, cp, d, ti);

  task at(input real t);
    #(t - $realtime);
  endtask

  initial begin
    // Clean: TI is stable long before the edge
    at(100);  ti = 1;
    at(500);  cp = 1;
    at(509);  $display("q %b at 509", q);
    at(511);  $display("q %b at 511", q);
    at(600);  cp = 0;
    // Violation: TI falls 15 before the edge at 1500
    at(1485); ti = 0;
    at(1500); cp = 1;
    at(1509); $display("q %b at 1509", q);
    at(1511); $display("q %b at 1511", q);
    at(1600); cp = 0;
    at(1700); $display("q %b at 1700", q);
    // The next clean edge clocks TI in again
    at(2500); cp = 1;
    at(2600); $display("q %b at 2600", q);
    $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^(q|ntf) ' $tag.raw > $tag.sum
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
q x at 509
q 1 at 511
q 1 at 1509
ntf 1510000
q x at 1511
q x at 1700
q 0 at 2600
EOF2
diff -u gold.sum o.sum
