set -xe

pwd
which nvc

# Pass S prefix and suffix live-range splitting: M4 sub-automata plus V0 ring.
nvc -a $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=fv_prefix.il fv_prefix
grep -q 'm4_.*_seq_q' fv_prefix.il
grep -q 'sva_lv_0_turn' fv_prefix.il
if grep -q 'lv_pool_overflow' fv_prefix.il; then
  echo "bounded split prefix core unexpectedly used a pooled overflow assert"
  exit 1
fi

nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=fv_suffix.il fv_suffix
grep -q 'm4_.*_seq_q' fv_suffix.il
grep -q 'sva_lv_0_turn' fv_suffix.il
if grep -q 'lv_pool_overflow' fv_suffix.il; then
  echo "bounded split suffix core unexpectedly used a pooled overflow assert"
  exit 1
fi

nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=fv_repeat.il fv_repeat
grep -q 'm4_.*_seq_q' fv_repeat.il

# V3 in-order FIFO and goto pools.
for top in fv_fifo fv_goto; do
  nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=$top.il $top
  grep -q 'cell \$assert \\lv_pool_overflow_0' $top.il
  if grep -q 'sva_lv_' $top.il; then
    echo "$top unexpectedly emitted the V0 ring"
    exit 1
  fi
  if grep -q 'cell \$anyseq \|cell \$anyconst ' $top.il; then
    echo "$top uses \$anyseq/\$anyconst"
    exit 1
  fi
done

# V1 out-of-order ID tracker and sparse range pools.
for top in fv_id fv_sparse; do
  nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=$top.il $top
  grep -q 'cell \$assert \\lv_pool_overflow_0' $top.il
  if grep -q 'sva_lv_' $top.il; then
    echo "$top unexpectedly emitted the V0 ring"
    exit 1
  fi
  if grep -q 'cell \$anyseq \|cell \$anyconst ' $top.il; then
    echo "$top uses \$anyseq/\$anyconst"
    exit 1
  fi
done

# Cover and assume directives with pooled local vars both emit the overflow
# assertion as a $assert (never $assume).
nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=fv_cover.il fv_cover
grep -q 'cell \$cover \\sva_0_cover' fv_cover.il
grep -q 'cell \$assert \\lv_pool_overflow_0' fv_cover.il

nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=fv_assume.il fv_assume
grep -q 'cell \$assume \\sva_0_assume' fv_assume.il
grep -q 'cell \$assert \\lv_pool_overflow_0' fv_assume.il
if grep -q 'cell \$assume \\lv_pool_overflow' fv_assume.il; then
  echo "overflow must be an assertion, never an assumption"
  exit 1
fi

# --formal-lv-slots controls the pool size and rejects out-of-range values.
cat > neg.sv <<'SVEOF'
module neg(input bit clk, input bit start, input bit [3:0] din,
           input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##[1:$] (rsp && dout == v);
  endproperty
  a0: assert property (p);
endmodule
SVEOF
nvc -a --no-save neg.sv --formal-lv-slots=2 --emit-formal-rtlil=neg2.il neg
nvc -a --no-save neg.sv --formal-lv-slots=4 --emit-formal-rtlil=neg4.il neg
grep -q 'cell \$assert \\lv_pool_overflow_0' neg2.il
grep -q 'cell \$assert \\lv_pool_overflow_0' neg4.il
# The emitted RTLIL for M=2 and M=4 must differ (pool size is honoured).
if cmp -s neg2.il neg4.il; then
  echo "--formal-lv-slots did not change the emitted pool"
  exit 1
fi
if nvc -a --no-save neg.sv --formal-lv-slots=1 --emit-formal-rtlil=bad1.il neg 2>bad1.err; then
  echo "expected clean error for --formal-lv-slots=1"
  exit 1
fi
grep -qi 'formal-lv-slots' bad1.err
if nvc -a --no-save neg.sv --formal-lv-slots=65 --emit-formal-rtlil=bad65.il neg 2>bad65.err; then
  echo "expected clean error for --formal-lv-slots=65"
  exit 1
fi
grep -qi 'formal-lv-slots' bad65.err

# When SymbiYosys is available, verify the overflow trap actually fires.
if command -v sby >/dev/null 2>&1 && command -v yosys >/dev/null 2>&1; then
  cat > wrap.v <<'VEOF'
module sby_top(input clk, input start, input [3:0] din, input rsp, input [3:0] dout);
  chk_formal u_mon(.CLK(clk),.start(start),.din(din),.rsp(rsp),.dout(dout),.formal_fail_0());
endmodule
VEOF
  cat > chk.sv <<'SVEOF'
module chk(input bit CLK, input bit start, input bit [3:0] din,
           input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge CLK) (start, v = din) |-> ##[1:$] (rsp && dout == v);
  endproperty
  a0: assert property (p);
endmodule
SVEOF
  nvc -a --no-save chk.sv --formal-lv-slots=2 --emit-formal-rtlil=mon2.il chk
  yosys -q -p "read_rtlil mon2.il; read_verilog wrap.v; hierarchy -top sby_top; proc; flatten; opt; write_rtlil design.il"
  cat > bmc.sby <<'SEOF'
[options]
mode bmc
depth 8
[engines]
smtbmc bitwuzla
[script]
read_rtlil design.il
prep -top sby_top
[files]
design.il
SEOF
  if sby -f bmc.sby > sby.log 2>&1; then
    echo "expected lv_pool_overflow failure with --formal-lv-slots=2"
    exit 1
  fi
  grep -q 'lv_pool_overflow' sby.log
fi
