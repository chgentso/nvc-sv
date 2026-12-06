set -xe

# Options for module path delays: the typical delay is the default and
# --delay=min or --delay=max choose another value of a min:typ:max delay
# (including a specparam), and PATHPULSE$ gives the reject limits of the paths
# (IEEE 1800-2017 30.7).  The kernel, the islands and the fast engine give the
# same result.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path3.v <<'EOF2'
`timescale 1ns/1ps

// min:typ:max delays of path delays and specparams
module p_mtm (output y, input a);
  assign y = a;
  specify
    specparam tr = 1:2:3, tf = 4:5:6;
    (a => y) = (tr, tf);
  endspecify
endmodule

// Pulse limits (30.7): by default a pulse shorter than the delay is
// rejected, PATHPULSE$ gives the reject limit of all the paths of a module
// and PATHPULSE$a$y2 that of one path
module p_pdef (output y, input a);
  assign y = a;
  specify
    (a => y) = 10;
  endspecify
endmodule

module p_plim (output y1, y2, y3, input a);
  assign y1 = a;
  assign y2 = a;
  assign y3 = a;
  specify
    (a => y1) = 10;
    (a => y2) = 10;
    (a => y3) = 10;
    specparam PATHPULSE$ = 3;
    specparam PATHPULSE$a$y2 = (6, 6);
    specparam PATHPULSE$a$y3 = 0;
  endspecify
endmodule

module path3;
  reg a = 0;
  wire ym, yd, y1, y2, y3;
  p_mtm  um (.y(ym), .a(a));
  p_pdef ud (.y(yd), .a(a));
  p_plim up (.y1(y1), .y2(y2), .y3(y3), .a(a));

  always @(ym) $display("%0.3f mtm=%b", $realtime, ym);
  always @(yd) $display("%0.3f default=%b", $realtime, yd);
  always @(y1) $display("%0.3f reject3=%b", $realtime, y1);
  always @(y2) $display("%0.3f reject6=%b", $realtime, y2);
  always @(y3) $display("%0.3f reject0=%b", $realtime, y3);

  initial begin
    #100 a = 1;
    #100 a = 0;
    // Pulses of 2, 4 and 8 ns
    #100 a = 1;
    #2 a = 0;
    #100 a = 1;
    #4 a = 0;
    #100 a = 1;
    #8 a = 0;
    #100 $finish;
  end
endmodule
EOF2

cat >gold_typ.txt <<'EOF2'
5.000 mtm=0
10.000 default=0
10.000 reject0=0
10.000 reject6=0
10.000 reject3=0
102.000 mtm=1
110.000 reject0=1
110.000 reject6=1
110.000 reject3=1
110.000 default=1
205.000 mtm=0
210.000 reject0=0
210.000 reject6=0
210.000 reject3=0
210.000 default=0
302.000 mtm=1
307.000 mtm=0
310.000 reject0=1
312.000 reject0=0
404.000 mtm=1
411.000 mtm=0
412.000 reject0=1
412.000 reject3=1
416.000 reject0=0
416.000 reject3=0
508.000 mtm=1
516.000 reject6=1
516.000 reject0=1
516.000 reject3=1
519.000 mtm=0
524.000 reject6=0
524.000 reject0=0
524.000 reject3=0
EOF2

cat >gold_min.txt <<'EOF2'
4.000 mtm=0
10.000 default=0
10.000 reject0=0
10.000 reject6=0
10.000 reject3=0
101.000 mtm=1
110.000 reject0=1
110.000 reject6=1
110.000 reject3=1
110.000 default=1
204.000 mtm=0
210.000 reject0=0
210.000 reject6=0
210.000 reject3=0
210.000 default=0
301.000 mtm=1
306.000 mtm=0
310.000 reject0=1
312.000 reject0=0
403.000 mtm=1
410.000 mtm=0
412.000 reject0=1
412.000 reject3=1
416.000 reject0=0
416.000 reject3=0
507.000 mtm=1
516.000 reject6=1
516.000 reject0=1
516.000 reject3=1
518.000 mtm=0
524.000 reject6=0
524.000 reject0=0
524.000 reject3=0
EOF2

cat >gold_max.txt <<'EOF2'
6.000 mtm=0
10.000 default=0
10.000 reject0=0
10.000 reject6=0
10.000 reject3=0
103.000 mtm=1
110.000 reject0=1
110.000 reject6=1
110.000 reject3=1
110.000 default=1
206.000 mtm=0
210.000 reject0=0
210.000 reject6=0
210.000 reject3=0
210.000 default=0
310.000 reject0=1
312.000 reject0=0
405.000 mtm=1
412.000 reject0=1
412.000 reject3=1
412.000 mtm=0
416.000 reject0=0
416.000 reject3=0
509.000 mtm=1
516.000 reject6=1
516.000 reject0=1
516.000 reject3=1
520.000 mtm=0
524.000 reject6=0
524.000 reject0=0
524.000 reject3=0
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
  nvc --work=wd$tag -a path3.v -e $opt path3
  nvc --work=wo$tag -a path3.v -e --rtl-islands=off $opt path3
  run d nvc --work=wd$tag -r path3
  run o nvc --work=wo$tag -r path3
  diff -u gold_$tag.txt o.txt
  diff -u o.txt d.txt
  if [ -n "$all" ]; then
    nvc --work=wf$tag -a path3.v -e --sv-engine=fast $opt path3
    run f nvc --work=wf$tag -r path3
    diff -u o.txt f.txt
  fi
}

check typ "" all
check min "--delay=min" 
check max "--delay=max" 
