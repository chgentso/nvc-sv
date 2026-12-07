set -xe

# A module with specify paths whose combinational logic sits inside a generate
# block must still have its generate processes ejected under VLOG_F_PATH_ALL so
# within-step zero-delay glitches match --rtl-islands=off in all engines.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >path_gen1.v <<'EOF2'
`timescale 1ns/1ps

module p_gen_glitch (output y, input a, b);
  wire n1, n2, g;
  generate
    if (1) begin : g_comb
      assign n1 = ~a;
      assign n2 = ~n1;
      assign g  = a ^ n2;    // 0 -> 1 -> 0 zero-delay glitch when a toggles
      assign y  = b ^ g;
    end
  endgenerate

  specify
    specparam PATHPULSE$ = (2, 2);
    (a => y) = (2, 2);
    (b => y) = (10, 10);
  endspecify
endmodule

module path_gen1;
  reg a = 0, b = 0;
  wire y;

  p_gen_glitch u0 (.y(y), .a(a), .b(b));

  always @(y) $display("%0.3f y=%b", $realtime, y);

  initial begin
    #10 b = 1;    // schedules y -> 1 at t=20
    #5  a = 1;    // t=15: zero-delay glitch 1->0->1 on y cancels t=20, reschedules to t=17
    #20 $finish;
  end
endmodule
EOF2

cat >gold.txt <<'EOF2'
2.000 y=0
17.000 y=1
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wd -a path_gen1.v -e path_gen1
nvc --work=wo -a path_gen1.v -e --rtl-islands=off path_gen1
nvc --work=wf -a path_gen1.v -e --sv-engine=fast path_gen1
run d nvc --work=wd -r path_gen1
run o nvc --work=wo -r path_gen1
run f nvc --work=wf -r path_gen1
diff -u gold.txt o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
