set -xe

# Timing check events: an "edge" event covers both edges, a bit select names
# just that bit of a vector, and a &&& condition on the reference event must
# hold at the event.  $width and $period need an edge reference event
# (IEEE 1800-2017 31.4.4, 31.4.5).

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >edge.v <<'EOF2'
`timescale 1ns/1ps
module ec (input clk, input [1:0] d, input en);
  reg n1 = 1'b0, n2 = 1'b0;
  specify
    $setuphold(edge clk, d[1], 0.5, 0.3, n1);
    $setuphold(posedge clk &&& en, d[0], 0.5, 0.3, n2);
  endspecify
endmodule

module edgetop;
  reg clk = 0, en = 1;
  reg [1:0] d = 0;
  integer c1 = 0, c2 = 0;
  ec u (.clk(clk), .d(d), .en(en));
  always @(u.n1) c1 = c1 + 1;
  always @(u.n2) c2 = c2 + 1;
  initial begin
    #10 clk = 1;
    #10 clk = 0;
    #10 clk = 1;
    #10 clk = 0;
    #10 clk = 1;
    #5 $display("c1=%0d c2=%0d", c1, c2);
    $finish;
  end
  initial begin
    #9.8 d[0] = 1;       // setup violation of the posedge at 10
    #0.1 d[1] = 1;       // setup violation of the edge at 10
    #9.9 d = 0;          // 19.8: d[1] against the negedge at 20; d[0] is not
    #10.1 d[0] = 1;      // 29.9: en is low at the edge at 30
    #10 d[1] = 1;        // 39.9: the negedge at 40
    #0.2 d[0] = 0;       // 40.1: no edge nearby
    #9.8 d[0] = 1;       // 49.9: d[0] alone does not concern the edge check
  end
  initial begin
    #25 en = 0;
    #10 en = 1;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep '^c1=' $tag.raw > $tag.txt || true
}

nvc --work=wd -a edge.v -e edgetop
nvc --work=wo -a edge.v -e --rtl-islands=off edgetop
nvc --work=wf -a edge.v -e --sv-engine=fast edgetop
run d nvc --work=wd -r edgetop
run o nvc --work=wo -r edgetop
run f nvc --work=wf -r edgetop
echo 'c1=3 c2=2' >gold.txt
diff -u gold.txt d.txt
diff -u gold.txt o.txt
diff -u gold.txt f.txt

for flag in --no-timing-checks --no-specify; do
  t=$(echo ${flag#--no-} | cut -c1-4)
  nvc --work=x1$t -a edge.v -e $flag edgetop
  nvc --work=x2$t -a edge.v -e $flag --rtl-islands=off edgetop
  nvc --work=x3$t -a edge.v -e $flag --sv-engine=fast edgetop
  run n1$t nvc --work=x1$t -r edgetop
  run n2$t nvc --work=x2$t -r edgetop
  run n3$t nvc --work=x3$t -r edgetop
  echo 'c1=0 c2=0' >gold0.txt
  diff -u gold0.txt n1$t.txt
  diff -u gold0.txt n2$t.txt
  diff -u gold0.txt n3$t.txt
done

# The reference event of $width and $period must be an edge
cat >bad.v <<'EOF2'
module bad (input p);
  specify
    $width(p, 1.0);
    $period(p, 2.0);
    $width(posedge p, 1.0);
  endspecify
endmodule
EOF2
! nvc --work=wb -a bad.v 2>err.txt
test $(grep -c 'the reference event of this timing check must be an edge specification' err.txt) = 2
