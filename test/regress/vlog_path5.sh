set -xe

# --no-timing-checks keeps the path delays of a cell and drops its timing
# checks, --no-specify drops the path delays as well (IEEE 1800-2017 30.4, 31).
# The kernel, the islands and the fast engine give the same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path5.v <<'EOF2'
`timescale 1ns/1ps

// A cell with a path delay and timing checks that corrupt the stored bit:
// --no-timing-checks keeps the path delay and --no-specify drops it
module p_ff (output Q, input C, D);
  reg q_r = 1'b0;
  reg ntf = 1'b0;
  assign Q = q_r;
  always @(posedge C) q_r <= D;
  always @(ntf) q_r <= 1'bx;
  specify
    (C => Q) = (0.7, 0.9);
    $setup(D, posedge C, 0.5, ntf);
    $hold(posedge C, D, 0.3, ntf);
  endspecify
endmodule

module path5;
  reg clk = 0, d = 0;
  wire q;
  p_ff uf (.Q(q), .C(clk), .D(d));

  always @(q) if ($realtime > 0.5) $display("%0.3f q=%b", $realtime, q);

  initial begin
    #5 clk = 1; d = 1;     // Setup violation: d changes with the edge
    #5 clk = 0;
    #10 clk = 1;
    #0.1 d = 0;            // Hold violation
    #20 $finish;
  end
endmodule
EOF2

cat >gold_typ.txt <<'EOF2'
0.900 q=0
** Error: 5ns: timing check violation: $hold(5ns, 5ns, 300ps)
5.900 q=x
** Error: 20100ps: timing check violation: $hold(20ns, 20100ps, 300ps)
EOF2

cat >gold_notc.txt <<'EOF2'
0.900 q=0
5.700 q=1
EOF2

cat >gold_nospec.txt <<'EOF2'
5.000 q=1
EOF2

# Keep the events and the reports of timing checks of a log, without the
# delta cycle which differs between the engines
run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^[0-9]+\.[0-9]+ |timing check violation' $tag.raw \
    | sed -E 's/(ns|ps|ms)\+[0-9]+:/\1:/' > $tag.txt
}

# All three engines, or the kernel and the default engine
check() {
  local tag=$1 opt=$2 all=$3
  nvc --work=wd$tag -a path5.v -e $opt path5
  nvc --work=wo$tag -a path5.v -e --rtl-islands=off $opt path5
  run d nvc --work=wd$tag -r path5
  run o nvc --work=wo$tag -r path5
  diff -u gold_$tag.txt o.txt
  diff -u o.txt d.txt
  if [ -n "$all" ]; then
    nvc --work=wf$tag -a path5.v -e --sv-engine=fast $opt path5
    run f nvc --work=wf$tag -r path5
    diff -u o.txt f.txt
  fi
}

check typ "" all
check notc "--no-timing-checks" 
check nospec "--no-specify" 
