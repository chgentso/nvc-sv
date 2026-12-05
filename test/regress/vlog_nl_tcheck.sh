set -xe

# Netlist-shaped cell with a specify block: a path delay and $setup/$hold
# timing checks that drive a notifier which corrupts the stored bit.  A
# violation is reported by default; --no-timing-checks and --no-specify
# remove the checks and their notifier updates, in every engine.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tcheck.v <<'EOF2'
`timescale 1ns/1ps

`celldefine
module nl_dff_t (output Q, input C, D);
  reg q_r = 1'b0;
  reg ntf = 1'b0;
  assign #0.1 Q = q_r;
  always @(posedge C) q_r <= D;
  always @(ntf) q_r <= 1'bx;
  specify
    (C => Q) = (0.1, 0.1);
    $setup(D, posedge C, 0.5, ntf);
    $hold(posedge C, D, 0.3, ntf);
  endspecify
endmodule
`endcelldefine

module tcheck;
  reg clk = 0, d = 0;
  wire q;
  nl_dff_t u_ff (.Q(q), .C(clk), .D(d));
  always #5 clk = ~clk;
  initial begin
    #2 d = 1;               // stable long before the edge at 5
    #12.8 d = 0;            // 0.2 ns before the edge at 15: setup violation
    #8 d = 1;               // 22.8: 2.2 ns before the edge at 25, no violation
    #2.3 d = 0;             // 0.1 ns after the edge at 25: hold violation
    #20;
    $display("final q=%b", q);
    $finish;
  end
  always @(q) $display("%0t q=%b", $time, q);
endmodule
EOF2

# Remove the engine-specific parts of a log so that runs compare per time step
run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | sed -E 's/(ns|ps|ms)\+[0-9]+:/\1:/' > $tag.txt
}

nvc --work=wd -a tcheck.v -e tcheck
nvc --work=wo -a tcheck.v -e --rtl-islands=off tcheck
nvc --work=wf -a tcheck.v -e --sv-engine=fast tcheck
run d nvc --work=wd -r tcheck
run o nvc --work=wo -r tcheck
run f nvc --work=wf -r tcheck
diff -u o.txt d.txt
diff -u o.txt f.txt
grep -q 'timing check violation: \$setup' o.txt
grep -q 'q=x' o.txt

for flag in --no-timing-checks --no-specify; do
  t=$(echo ${flag#--no-} | cut -c1-4)
  nvc --work=x1$t -a tcheck.v -e $flag tcheck
  nvc --work=x2$t -a tcheck.v -e $flag --rtl-islands=off tcheck
  nvc --work=x3$t -a tcheck.v -e $flag --sv-engine=fast tcheck
  run n1$t nvc --work=x1$t -r tcheck
  run n2$t nvc --work=x2$t -r tcheck
  run n3$t nvc --work=x3$t -r tcheck
  diff -u n2$t.txt n1$t.txt
  diff -u n2$t.txt n3$t.txt
  ! grep -q 'timing check' n2$t.txt
  ! grep -q 'q=x' n2$t.txt
  grep -q '^final q=' n2$t.txt
done

# Also accepted as a global option, and in a combined elaborate-and-run
run g nvc --no-timing-checks --work=wg -a tcheck.v -e tcheck -r
! grep -q 'timing check' g.txt
run h nvc --work=wh -a tcheck.v -e --no-specify tcheck -r
! grep -q 'timing check' h.txt
