set -xe

# $width, $period and $skew (IEEE 1800-2017 31.4.1, 31.4.4, 31.4.5): limits,
# the $width threshold (strict at both ends), conditions with &&&, the
# notifier toggle (x becomes 0, then 1, 0, ...), and --no-timing-checks.
# Every engine gives the same log.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >wps.v <<'EOF2'
`timescale 1ns/1ps

// High pulses narrower than 1.0 and wider than 0.2, reported at the fall
module w_hi (input P, input en);
  reg ntf;
  always @(ntf) $display("N %0.3f w_hi %b", $realtime, ntf);
  specify
    $width(posedge P &&& en, 1.0, 0.2, ntf);
  endspecify
endmodule

// Low pulses narrower than 0.6, no threshold, reported at the rise
module w_lo (input P);
  reg ntf;
  always @(ntf) $display("N %0.3f w_lo %b", $realtime, ntf);
  specify
    $width(negedge P, 0.6, 0, ntf);
  endspecify
endmodule

// Rise to rise shorter than 2.0, reported at the second rise
module p_hi (input P);
  reg ntf;
  always @(ntf) $display("N %0.3f p_hi %b", $realtime, ntf);
  specify
    $period(posedge P, 2.0, ntf);
  endspecify
endmodule

// A data event later than 1.0 after the last reference event
module s_cell (input A, B);
  reg ntf;
  always @(ntf) $display("N %0.3f s_cell %b", $realtime, ntf);
  specify
    $skew(posedge A, posedge B, 1.0, ntf);
  endspecify
endmodule

module wps;
  reg p = 0, en = 1, a = 0, b = 0;
  w_hi u1 (.P(p), .en(en));
  w_lo u2 (.P(p));
  p_hi u3 (.P(p));
  s_cell u4 (.A(a), .B(b));

  real w [0:6];
  real per [0:6];
  integer i;
  initial begin
    // Pulses of P: width w[i] and rise to rise period per[i]
    w[0] = 0.1;  per[0] = 3.0;
    w[1] = 0.2;  per[1] = 3.0;
    w[2] = 0.5;  per[2] = 3.0;
    w[3] = 0.99; per[3] = 2.0;
    w[4] = 1.0;  per[4] = 1.5;
    w[5] = 2.0;  per[5] = 2.5;
    w[6] = 0.3;  per[6] = 5.0;
    #10;
    for (i = 0; i < 7; i = i + 1) begin
      p = 1;
      #(w[i]) p = 0;
      #(per[i] - w[i]);
    end
  end
  initial #17 en = 0;

  task pulse_a;
    begin a = 1; #0.1 a = 0; end
  endtask
  task pulse_b;
    begin b = 1; #0.1 b = 0; end
  endtask
  initial begin
    // B before any A: not checked
    #5 pulse_b;
    #4.9 pulse_a;           // 10
    #0.4 pulse_b;           // 10.5, 0.5 late: ok
    #0.9 pulse_b;           // 11.5, 1.5 late: violation
    #8.4 fork pulse_a; pulse_b; join   // 20, simultaneous: ok
    #0.9 pulse_b;           // 21.0, exactly 1.0 late: ok
    #0.1 pulse_b;           // 21.2, 1.2 late: violation
    #8.7 pulse_a;           // 30
    #1 pulse_a;             // 31.1, a second reference event
    #0.4 pulse_b;           // 31.6, 0.5 late: ok
    #20 $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | sed -E 's/(ns|ps|ms)\+[0-9]+:/\1:/' > $tag.txt
  awk '/timing check violation/ { t = $3; sub(/:$/, "", t); name = $7; sub(/\(.*/, "", name); next }
       /instance/ { print t, name, $NF }
       /^N / { print }' $tag.txt | LC_ALL=C sort > $tag.sum
}

nvc --work=wd -a wps.v -e wps
nvc --work=wo -a wps.v -e --rtl-islands=off wps
nvc --work=wf -a wps.v -e --sv-engine=fast wps
run d nvc --work=wd -r wps
run o nvc --work=wo -r wps
run f nvc --work=wf -r wps
diff -u o.sum d.sum
diff -u o.sum f.sum

# u1: the only high pulse of 0.2 to 1.0 ns while en is set (16.5); u2: low
# pulses shorter than 0.6 ns (22.5, 25.0); u3: rise to rise 1.5 ns (22.5);
# u4: B events more than 1 ns after the last A event (11.5, 21.2, but not
# 20.0 or 21.0).  The notifier starts at x, so the first toggle gives 0.
cat >gold.sum <<'EOF2'
11500ps $skew ':wps:u4'
16500ps $width ':wps:u1'
21200ps $skew ':wps:u4'
22500ps $period ':wps:u3'
22500ps $width ':wps:u2'
25ns $width ':wps:u2'
N 11.500 s_cell 0
N 16.500 w_hi 0
N 21.200 s_cell 1
N 22.500 p_hi 0
N 22.500 w_lo 0
N 25.000 w_lo 1
EOF2
diff -u gold.sum o.sum

for flag in --no-timing-checks --no-specify; do
  t=$(echo ${flag#--no-} | cut -c1-4)
  nvc --work=x1$t -a wps.v -e $flag wps
  nvc --work=x2$t -a wps.v -e $flag --rtl-islands=off wps
  nvc --work=x3$t -a wps.v -e $flag --sv-engine=fast wps
  run n1$t nvc --work=x1$t -r wps
  run n2$t nvc --work=x2$t -r wps
  run n3$t nvc --work=x3$t -r wps
  diff -u n2$t.sum n1$t.sum
  diff -u n2$t.sum n3$t.sum
  ! grep -q 'timing check' n2$t.txt
  ! grep -q '^N ' n2$t.txt
done
