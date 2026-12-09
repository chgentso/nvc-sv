set -xe

# $setuphold and $recrem (IEEE 1800-2017 31.3, 31.9): one window around the
# reference event.  Positive limits (sh_pos), a negative setup limit so the
# window lies after the clock edge (sh_negs), a negative hold limit so it
# lies before it (sh_negh), and $recrem (rr_cell).  A violation toggles the
# notifier.  Every engine gives the same log, and --no-timing-checks and
# --no-specify remove the checks.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tchk.v <<'EOF2'
`timescale 1ns/1ps

// Window (-0.5, 0.3), the edge itself belongs to the hold limit
module sh_pos (output Q, input C, D);
  reg q_r = 1'b0, ntf = 1'b0;
  assign Q = q_r;
  always @(posedge C) q_r <= D;
  always @(ntf) q_r <= 1'bx;
  specify
    $setuphold(posedge C, D, 0.5, 0.3, ntf);
  endspecify
endmodule

// Window (0.2, 0.6) after the clock edge, exclusive of its end points
module sh_negs (output Q, input C, D);
  reg q_r = 1'b0, ntf = 1'b0;
  wire C_d, D_d;
  assign Q = q_r;
  always @(posedge C_d) q_r <= D_d;
  always @(ntf) q_r <= 1'bx;
  specify
    $setuphold(posedge C, D, -0.2, 0.6, ntf, , , C_d, D_d);
  endspecify
endmodule

// Window (-0.6, -0.2) before the clock edge
module sh_negh (output Q, input C, D);
  reg q_r = 1'b0, ntf = 1'b0;
  wire C_d, D_d;
  assign Q = q_r;
  always @(posedge C_d) q_r <= D_d;
  always @(ntf) q_r <= 1'bx;
  specify
    $setuphold(posedge C, D, 0.6, -0.2, ntf, , , C_d, D_d);
  endspecify
endmodule

// Recovery 0.5 and removal 0.3 of a reset release against the clock: the
// same window as sh_pos with the reset release in place of the data
module rr_cell (output Q, input C, R);
  reg q_r = 1'b0, ntf = 1'b0;
  assign Q = q_r;
  always @(posedge C) q_r <= 1'b1;
  always @(ntf) q_r <= 1'bx;
  specify
    $recrem(posedge R, posedge C, 0.5, 0.3, ntf);
  endspecify
endmodule

module tchk;
  reg clk = 0, d = 0, r = 0;
  wire q1, q2, q3, q4;
  sh_pos  u1 (.Q(q1), .C(clk), .D(d));
  sh_negs u2 (.Q(q2), .C(clk), .D(d));
  sh_negh u3 (.Q(q3), .C(clk), .D(d));
  rr_cell u4 (.Q(q4), .C(clk), .R(r));

  // The clock rises at 15, 25, ... and the data and the reset release come
  // at offsets from the edge of scenario i at 15 + 10 * i
  real off [0:9];
  integer i;
  initial begin
    off[0] = -2.0; off[1] = -0.4; off[2] = -0.2; off[3] = -0.1;
    off[4] = 0.0;  off[5] = 0.1;  off[6] = 0.2;  off[7] = 0.3;
    off[8] = 0.6;  off[9] = 0.8;
    #(15.0 + off[0]);
    for (i = 0; i < 10; i = i + 1) begin
      d = ~d;
      r = 1;
      #1.5 r = 0;
      if (i < 9) #(10.0 + off[i + 1] - off[i] - 1.5);
    end
    #20 $finish;
  end
  initial begin
    clk = 0;
    #5 forever begin clk = 1; #5 clk = 0; #5; end
  end
endmodule
EOF2

# Time and instance of each violation
run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | sed -E 's/(ns|ps|ms)\+[0-9]+:/\1:/' > $tag.txt
  awk '/timing check violation/ { t = $3; sub(/:$/, "", t); name = $7; sub(/\(.*/, "", name); next }
       /instance/ { print t, name, $NF }' $tag.txt | LC_ALL=C sort > $tag.sum
}

nvc --work=wd -a tchk.v -e tchk
nvc --work=wo -a tchk.v -e --rtl-islands=off tchk
nvc --work=wf -a tchk.v -e --sv-engine=fast tchk
run d nvc --work=wd -r tchk
run o nvc --work=wo -r tchk
run f nvc --work=wf -r tchk
diff -u o.sum d.sum
diff -u o.sum f.sum

# Scenario i has the clock edge at 15 + 10 * i ns and the data and the
# reset release at the offsets in the table: sh_pos (u1) and rr_cell (u4)
# report -0.5 < offset < 0.3, sh_negs (u2) 0.2 < offset < 0.6, sh_negh (u3)
# -0.6 < offset < -0.2, each when the later of the delayed events happens
# (IEEE 1800-2017 31.9.1: a window with a negative limit is exclusive of its
# end points, so the data change 0.2 after the edge is not a violation)
cat >gold.sum <<'EOF2'
25ns $recrem ':tchk:u4'
25ns $setuphold ':tchk:u1'
25ns $setuphold ':tchk:u3'
35ns $recrem ':tchk:u4'
35ns $setuphold ':tchk:u1'
45ns $recrem ':tchk:u4'
45ns $setuphold ':tchk:u1'
55ns $recrem ':tchk:u4'
55ns $setuphold ':tchk:u1'
65100ps $recrem ':tchk:u4'
65100ps $setuphold ':tchk:u1'
75200ps $recrem ':tchk:u4'
75200ps $setuphold ':tchk:u1'
85300ps $setuphold ':tchk:u2'
EOF2
diff -u gold.sum o.sum

for flag in --no-timing-checks --no-specify; do
  t=$(echo ${flag#--no-} | cut -c1-4)
  nvc --work=x1$t -a tchk.v -e $flag tchk
  nvc --work=x2$t -a tchk.v -e $flag --rtl-islands=off tchk
  nvc --work=x3$t -a tchk.v -e $flag --sv-engine=fast tchk
  run n1$t nvc --work=x1$t -r tchk
  run n2$t nvc --work=x2$t -r tchk
  run n3$t nvc --work=x3$t -r tchk
  diff -u n2$t.sum n1$t.sum
  diff -u n2$t.sum n3$t.sum
  ! grep -q 'timing check' n2$t.txt
done
