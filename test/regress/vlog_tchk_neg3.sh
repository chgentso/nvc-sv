set -xe

# The violation window of a check with a negative limit is exclusive of its
# end points, and a window smaller than two units of precision cannot give a
# violation (IEEE 1800-2017 31.9.1).  With a precision of 1 ps the window
# (0.200, 0.201) of w1 holds no time at all and (0.200, 0.202) of w2 holds
# 0.201 only.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tc.v <<'EOF2'
`timescale 1ns/1ps

module w1 (input C, D);
  reg ntf = 0;
  wire C_d, D_d;
  always @(ntf) $display("w1 %0d", $realtime * 1000);
  specify
    $setuphold(posedge C, D, -0.200, 0.201, ntf, , , C_d, D_d);
  endspecify
endmodule

module w2 (input C, D);
  reg ntf = 0;
  wire C_d, D_d;
  always @(ntf) $display("w2 %0d", $realtime * 1000);
  specify
    $setuphold(posedge C, D, -0.200, 0.202, ntf, , , C_d, D_d);
  endspecify
endmodule

module tchk;
  reg c = 0, d = 0;
  w1 i1 (c, d);
  w2 i2 (c, d);

  task at(input real t);
    #(t - $realtime);
  endtask

  initial begin
    at(100.0);   c = 1;
    at(100.2);   d = 1;       // the start of both windows
    at(150.0);   c = 0;
    at(200.0);   c = 1;
    at(200.201); d = 0;       // inside the window of w2 only
    at(250.0);   c = 0;
    at(300.0);   c = 1;
    at(300.202); d = 1;       // the end of the window of w2
    at(350.0);   c = 0;
    at(399.999); d = 0;       // 1 ps before the edge: not in a window after it
    at(400.0);   c = 1;
    at(450.0);   $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^w[0-9] ' $tag.raw > $tag.sum
}

nvc --work=wd -a tc.v -e tchk
nvc --work=wo -a tc.v -e --rtl-islands=off tchk
nvc --work=wf -a tc.v -e --sv-engine=fast tchk
run d nvc --work=wd -r tchk
run o nvc --work=wo -r tchk
run f nvc --work=wf -r tchk
diff -u o.sum d.sum
diff -u o.sum f.sum

echo 'w2 200201' > gold.sum
diff -u gold.sum o.sum
