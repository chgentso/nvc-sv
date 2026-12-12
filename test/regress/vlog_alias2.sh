set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_ACCESS NVC_ELAB_MIR NVC_GEN_SHARE

src=$TESTDIR/regress/vlog_alias2.sv

nvc --work=woff -a $src -e --rtl-islands=off vlog_alias2 -r > off.out
grep -q '^PASSED$' off.out

for eng in islands auto fast; do
  nvc --work=w_$eng -a $src -e --sv-engine=$eng vlog_alias2 -r > $eng.out
  grep -q '^PASSED$' $eng.out
done

NVC_GEN_SHARE=off nvc --work=wgs -a $src -e vlog_alias2 -r > gs.out
grep -q '^PASSED$' gs.out

nvc --work=wrh -a $src -e --sv-engine=fast vlog_alias2
nvc --work=wrh -r --access=auto vlog_alias2 > rh.out
grep -q '^PASSED$' rh.out

# Two-state check
cat > two_state_m2.sv << 'EOF'
module pe_2s(.P({a, b}), .Q(c[1:0]));
  inout [1:0] a, b;
  inout [3:0] c;
  wire [1:0] a, b;
  wire [3:0] c;
  assign c[3:2] = 2'b11;
endmodule
module top_m2_2s;
  wire [3:0] ep = 4'b1001;
  wire [1:0] eq = 2'b10;
  pe_2s u(.P(ep), .Q(eq));
  wire [7:0] x, y;
  alias x[3:0] = y[7:4];
  assign x[7:4] = 4'hA;
  assign x[3:0] = 4'h5;
  assign y[3:0] = 4'h3;
  initial begin
    #1;
    if (u.a !== 2'b10 || u.b !== 2'b01 || u.c !== 4'b1110)
      $fatal(1, "2s pe mismatch: %b %b %b", u.a, u.b, u.c);
    if (x !== 8'hA5 || y !== 8'h53)
      $fatal(1, "2s partial mismatch: %h %h", x, y);
    $display("PASSED");
    $finish;
  end
endmodule
EOF

nvc --work=w2s -a two_state_m2.sv -e --2state=all top_m2_2s -r > 2s.out
grep -q '^PASSED$' 2s.out
