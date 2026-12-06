set -xe

# The delayed reference and data signals of $setuphold and $recrem are
# copies of the signals of the check (IEEE 1800-2017 31.9.4), delayed when
# a negative limit requires it (31.9.3).  With --no-specify or
# --no-timing-checks they are copies without delay.  The kernel, the
# islands and the fast engine give the same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >tdly1.v <<'EOF2'
`timescale 1ns/1ps

// Registers which clock on delayed copies of the clock and data
module d_ff (output reg q, input c, d);
  wire c_dly, d_dly;
  reg ntf;
  always @(posedge c_dly) q <= d_dly;
  specify
    (c => q) = 1;
    $setuphold(posedge c, d, 0, 0, ntf, , , c_dly, d_dly);
  endspecify
endmodule

// Bit selects of a bus, a check by $recrem and a name with no check on
// a bit
module v_ff (output reg [1:0] q, input c, input [1:0] d, input r);
  wire c_dly;
  wire [1:0] d_dly;
  wire r_dly;
  reg ntf;
  always @(posedge c_dly) q <= d_dly;
  specify
    $setuphold(posedge c, d[0], 0, 0, ntf, , , c_dly, d_dly[0]);
    $setuphold(posedge c, d[1], 0, 0, ntf, , , c_dly, d_dly[1]);
    $recrem(posedge c, posedge r, 0, 0, ntf, , , , r_dly);
  endspecify
endmodule

// A negative setup limit delays the reference by 3 ns and the hold limit
// of 4 ns is kept, so the data is sampled 3 ns after the clock edge: a
// data change at 2 ns is seen by the register
module n_ff (output reg q, input c, d);
  wire c_dly, d_dly;
  reg ntf;
  always @(posedge c_dly) q <= d_dly;
  specify
    $setuphold(posedge c, d, -3, 4, ntf, , , c_dly, d_dly);
  endspecify
endmodule

// A negative hold limit delays the data by 2 ns (3 ns for --delay=max,
// and a pulse shorter than that passes)
module h_ff (output reg q, input c, d);
  wire c_dly, d_dly;
  reg ntf;
  always @(posedge c_dly) q <= d_dly;
  specify
    $setuphold(posedge c, d, 4, -2:-2:-3, ntf, , , c_dly, d_dly);
  endspecify
endmodule

// A pulse of the data shorter than the delay of 3 ns passes the delayed signal
module p_ff (output reg q, input c, d);
  wire c_dly, d_dly;
  reg ntf;
  always @(posedge c_dly) q <= d_dly;
  specify
    $setuphold(posedge c, d, 4, -3, ntf, , , c_dly, d_dly);
  endspecify
endmodule

module tdly1;
  reg c = 0, d = 0, r = 0, dp = 0;
  reg [1:0] dv = 0;
  wire q1, q3, q4, q5;
  wire [1:0] qv;

  d_ff u1 (q1, c, d);
  v_ff u2 (qv, c, dv, r);
  n_ff u3 (q3, c, d);
  h_ff u4 (q4, c, d);
  p_ff u5 (q5, c, dp);

  always @(q1)  $display("%0.3f q1=%b", $realtime, q1);
  always @(qv)  $display("%0.3f qv=%b", $realtime, qv);
  always @(q3)  $display("%0.3f q3=%b", $realtime, q3);
  always @(q4)  $display("%0.3f q4=%b", $realtime, q4);
  always @(q5)  $display("%0.3f q5=%b", $realtime, q5);

  initial begin
    #5 d = 1; dv = 2'b10;
    #5 c = 1;
    #2 d = 0;                  // Seen by n_ff (before 3 ns)
    #10 c = 0; d = 1; dv = 2'b01;
    #1.5 d = 0;                // 2.5 ns before the edge
    #2.5 c = 1;
    #10 c = 0;
    #4 dp = 1;
    #1.5 dp = 0;               // A pulse of 1.5 ns
    #2.5 c = 1;
    #10 $finish;
  end
endmodule
EOF2

# Keep the events of a log, without the delta cycle
run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -E '^[0-9]+\.[0-9]+ ' $tag.raw | sort -k1,1n -k2,2 > $tag.txt
}

check() {
  local tag=$1 opt=$2
  nvc --work=wd$tag -a tdly1.v -e $opt tdly1
  nvc --work=wo$tag -a tdly1.v -e --rtl-islands=off $opt tdly1
  nvc --work=wf$tag -a tdly1.v -e --sv-engine=fast $opt tdly1
  run d nvc --work=wd$tag -r tdly1
  run o nvc --work=wo$tag -r tdly1
  run f nvc --work=wf$tag -r tdly1
  diff -u gold_$tag.txt o.txt
  diff -u o.txt d.txt
  diff -u o.txt f.txt
}

cat >gold_typ.txt <<'EOF2'
10.000 q4=1
10.000 q5=0
10.000 qv=10
11.000 q1=1
13.000 q3=0
26.000 q4=0
26.000 qv=01
27.000 q1=0
44.000 q5=1
EOF2
cat >gold_max.txt <<'EOF2'
10.000 q4=1
10.000 q5=0
10.000 qv=10
11.000 q1=1
13.000 q3=0
26.000 qv=01
27.000 q1=0
44.000 q4=0
44.000 q5=1
EOF2
cat >gold_notc.txt <<'EOF2'
10.000 q3=1
10.000 q4=1
10.000 q5=0
10.000 qv=10
11.000 q1=1
26.000 q3=0
26.000 q4=0
26.000 qv=01
27.000 q1=0
EOF2
cat >gold_nospec.txt <<'EOF2'
10.000 q1=1
10.000 q3=1
10.000 q4=1
10.000 q5=0
10.000 qv=10
26.000 q1=0
26.000 q3=0
26.000 q4=0
26.000 qv=01
EOF2

check typ ""
check max "--delay=max"
check notc "--no-timing-checks"
check nospec "--no-specify"
