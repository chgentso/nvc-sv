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

# Verify unbounded overlapping local-variable lifetime gives a clean sorry
# for both assert and assume directives
cat > unb_assert.sv <<'EOF'
module unb_assert(input bit clk, input bit en, input bit a, input bit [3:0] d);
  property p_u;
    bit [3:0] v;
    @(posedge clk) (en, v = d) ##[1:$] a |-> (d == v);
  endproperty
  assert property (p_u);
endmodule
EOF
if nvc -a --no-save unb_assert.sv --emit-formal-rtlil=unb_a.il unb_assert 2>unb_a.err; then
  echo "expected unbounded assert with local vars to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*unbounded overlapping local-variable lifetime' unb_a.err

cat > unb_assume.sv <<'EOF'
module unb_assume(input bit clk, input bit en, input bit a, input bit [3:0] d);
  property p_u;
    bit [3:0] v;
    @(posedge clk) (en, v = d) ##[1:$] a |-> (d == v);
  endproperty
  assume property (p_u);
endmodule
EOF
if nvc -a --no-save unb_assume.sv --emit-formal-rtlil=unb_m.il unb_assume 2>unb_m.err; then
  echo "expected unbounded assume with local vars to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*unbounded overlapping local-variable lifetime' unb_m.err
