set -xe

pwd
which nvc

# Pure static bounded K-slot duplication for assert, cover, and assume (no $anyseq)
nvc -a $TESTDIR/regress/formallvar1.sv --emit-formal-rtlil=formallvar1.il formallvar1
grep -q '^module \\formallvar1_formal' formallvar1.il
if grep -q 'cell \$anyseq ' formallvar1.il; then
  echo "unexpected \$anyseq in bounded K-slot local-variable monitor"
  exit 1
fi
grep -q '^  cell \$assert \\sva_0_assert' formallvar1.il
grep -q '^  cell \$cover \\sva_1_cover' formallvar1.il
grep -q '^  cell \$assume \\sva_2_assume' formallvar1.il
grep -q 'sva_lv_0_turn0' formallvar1.il
grep -q 'sva_lv_1_turn0' formallvar1.il
grep -q 'sva_lv_2_turn0' formallvar1.il

# M7b: unbounded local-variable sequences in implication antecedents without
# first_match stop with a clean sorry (first-match retirement on LHS would be
# unsound), while first_match(...) uses verified M-slot pools with a mandatory
# $assert(!lv_pool_overflow) and zero $anyseq/$anyconst.
for kw in assert assume; do
cat > unb_nofm_$kw.sv <<EOF
module unb_nofm_$kw(input bit clk, input bit en, input bit a, input bit [3:0] d);
  property p_u;
    bit [3:0] v;
    @(posedge clk) (en, v = d) ##[1:\$] a |-> (d == v);
  endproperty
  $kw property (p_u);
endmodule
EOF
if nvc -a --no-save unb_nofm_$kw.sv --emit-formal-rtlil=unb_nofm_$kw.il unb_nofm_$kw 2>unb_nofm_$kw.err; then
  echo "expected unbounded LHS $kw without first_match to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*first_match' unb_nofm_$kw.err

cat > unb_$kw.sv <<EOF
module unb_$kw(input bit clk, input bit en, input bit a, input bit [3:0] d);
  property p_u;
    bit [3:0] v;
    @(posedge clk) first_match((en, v = d) ##[1:\$] a) |-> (d == v);
  endproperty
  $kw property (p_u);
endmodule
EOF
nvc -a --no-save unb_$kw.sv --emit-formal-rtlil=unb_$kw.il unb_$kw
grep -q 'cell \$assert \\lv_pool_overflow_0' unb_$kw.il
if grep -q 'cell \$anyseq \|cell \$anyconst ' unb_$kw.il; then
  echo "unexpected \$anyseq/\$anyconst in unbounded $kw pool"
  exit 1
fi
done
