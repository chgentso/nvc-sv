set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_ACCESS NVC_ELAB_MIR NVC_GEN_SHARE

src=$TESTDIR/regress/vlog_portexpr3.v

nvc --work=woff -a $src -e --rtl-islands=off vlog_portexpr3 -r > off.out
grep -q '^PASSED$' off.out

for eng in islands auto fast; do
  nvc --work=w_$eng -a $src -e --sv-engine=$eng vlog_portexpr3 -r > $eng.out
  grep -q '^PASSED$' $eng.out
done

NVC_GEN_SHARE=off nvc --work=wgs -a $src -e vlog_portexpr3 -r > gs.out
grep -q '^PASSED$' gs.out

nvc --work=wrh -a $src -e --sv-engine=fast vlog_portexpr3
nvc --work=wrh -r --access=auto vlog_portexpr3 > rh.out
grep -q '^PASSED$' rh.out

# Two-state check (no z assertions)
cat > two_state.sv << 'EOF'
module aliasv(.PLUS(w), .MINUS(w));
  inout [7:0] w;
  wire [7:0] w;
endmodule
module top_2s;
  wire [7:0] a, b;
  reg [7:0] d = 8'h3C;
  assign a = d;
  aliasv u(.PLUS(a), .MINUS(b));
  wire [7:0] r = b;
  initial begin
    #1;
    if (r !== 8'h3C || b !== 8'h3C) $fatal(1, "2s mismatch: %h %h", r, b);
    d = 8'hC3;
    #1;
    if (r !== 8'hC3 || b !== 8'hC3) $fatal(1, "2s update mismatch: %h %h", r, b);
    $display("PASSED");
    $finish;
  end
endmodule
EOF

nvc --work=w2s -a two_state.sv -e --2state=all top_2s -r > 2s.out
grep -q '^PASSED$' 2s.out
