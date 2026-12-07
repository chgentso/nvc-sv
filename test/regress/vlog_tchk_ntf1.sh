set -xe

# The notifier of a timing check ($hold, $setuphold, $width) is toggled in
# the time step of the violation, in the postponed region.  What reads it
# outside the cell (a continuous assignment to an output port, a
# continuous assignment and an always block of the parent) sees the new
# value in that time step in every engine, as with --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >ntf.v <<'EOF2'
`timescale 1ns/1ps

module hcell (output ho, input c, d);
  reg n = 1'b0;
  assign ho = n;
  specify
    $hold(posedge c, d, 3, n);
  endspecify
endmodule

module scell (output [1:0] so, input c, d);
  reg n = 1'b0;
  assign so = {n, ~n};
  specify
    $setuphold(posedge c, d, 2, 2, n);
  endspecify
endmodule

module wcell (output wo, input p);
  reg n = 1'b0;
  assign wo = n;
  specify
    $width(posedge p, 5, 0, n);
  endspecify
endmodule

module ntf;
  reg hc = 0, hd = 0, sc = 0, sd = 0, p = 0;
  wire ho, wo;
  wire [1:0] so;
  hcell u1 (ho, hc, hd);
  scell u2 (so, sc, sd);
  wcell u3 (wo, p);

  // Continuous assignments of the parent
  wire hn = ~ho;
  wire [1:0] sx = so ^ 2'b01;
  // Always blocks of the parent
  reg hq = 0;
  always @(ho) begin hq = ho; $display("A %0t ho=%b hq=%b", $time, ho, hq); end
  always @(hn) $display("A %0t hn=%b", $time, hn);
  always @(so) $display("A %0t so=%b", $time, so);
  always @(sx) $display("A %0t sx=%b", $time, sx);
  always @(wo) $display("A %0t wo=%b", $time, wo);

  initial begin
    #10 hc = 1; #1 hd = 1;      // hold violation at 11
    #7 hd = 0; #1 hc = 0;
    #1 sd = 1;                  // 19: setup violation at 20
    #1 sc = 1;                  // 20
    #1 sd = 0;                  // 21: hold violation
    #9 p = 1;                   // 30
    #2 p = 0;                   // 32: width violation
    #20 $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^A ' $tag.raw | LC_ALL=C sort > $tag.sum
}

nvc --work=wd -a ntf.v -e ntf
nvc --work=wo -a ntf.v -e --rtl-islands=off ntf
nvc --work=wf -a ntf.v -e --sv-engine=fast ntf
nvc --work=wn -a ntf.v -e ntf
run d nvc --work=wd -r ntf
run o nvc --work=wo -r ntf
run f nvc --work=wf -r ntf
run n nvc --work=wn -r --no-island-fast ntf
diff -u o.sum d.sum
diff -u o.sum f.sum
diff -u o.sum n.sum

cat >gold.sum <<'EOF2'
A 0 hn=1
A 0 ho=0 hq=0
A 0 so=01
A 0 sx=00
A 0 wo=0
A 11000 hn=0
A 11000 ho=1 hq=1
A 21000 so=10
A 21000 sx=11
A 22000 so=01
A 22000 sx=00
A 33000 wo=1
EOF2
diff -u gold.sum o.sum
