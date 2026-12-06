set -xe

# A module whose path delays are all zero (the placeholder paths of a
# library) has nothing to apply: its logic stays in svsim and the islands,
# the output of the module is connected like one without paths.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path7.v <<'EOF2'
`timescale 1ns/1ps
module p_zero (output y, input a, b);
  assign y = a & b;
  specify
    (a => y) = (0:0:0, 0:0:0);
    (b *> y) = 0;
    specparam PATHPULSE$ = 0;
  endspecify
endmodule

module path7;
  reg a = 0, b = 0;
  wire y;
  p_zero u (.y(y), .a(a), .b(b));
  always @(y) $display("%0.3f y=%b", $realtime, y);
  initial begin
    #10 a = 1; b = 1;
    #10 b = 0;
    #10 $finish;
  end
endmodule
EOF2

nvc --work=wo -a path7.v -e --rtl-islands=off path7 -r > o.txt 2>&1
NVC_SVSIM_STATS=1 nvc --work=wf -a path7.v -e --sv-engine=fast path7 -r > f.raw 2>&1
grep '^[0-9]' o.txt > o.ev
grep '^[0-9]' f.raw > f.ev
diff -u o.ev f.ev
grep -q '^20.000 y=0' f.ev
grep '^SVSIM-DESC: WF.P_ZERO#0 ' f.raw | grep -q 'cones=1'
! grep '^SVSIM-DESC: WF.P_ZERO#0 ' f.raw | grep -q 'sva_kernel'
