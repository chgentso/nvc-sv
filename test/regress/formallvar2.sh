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

  # M7b review regressions:
  # 1. Out-of-order completion and simultaneous 2-slot retirement with M=2
  #    must both PASS (V1 pool, never false V3 overflow).
  cat > ooo_dut.v <<'VEOF'
module dut(input clk, output start, output [3:0] din, output rsp, output [3:0] dout);
  reg [2:0] c = 0;
  always @(posedge clk) c <= c + 3'd1;
  assign start = (c == 3'd0) || (c == 3'd1) || (c == 3'd3);
  assign din = (c == 3'd0) ? 4'd1 : ((c == 3'd1) ? 4'd2 : 4'd3);
  assign rsp = (c == 3'd2) || (c == 3'd4) || (c == 3'd5);
  assign dout = (c == 3'd2) ? 4'd2 : ((c == 3'd4) ? 4'd1 : 4'd3);
endmodule
module sby_top(input clk);
  wire start, rsp; wire [3:0] din, dout;
  dut u_dut(.clk(clk),.start(start),.din(din),.rsp(rsp),.dout(dout));
  chk_formal u_mon(.CLK(clk),.start(start),.din(din),.rsp(rsp),.dout(dout),.formal_fail_0());
endmodule
VEOF
  yosys -q -p "read_verilog ooo_dut.v; read_rtlil mon2.il; hierarchy -top sby_top; proc; flatten; opt; write_rtlil ooo.il"
  sed 's/design.il/ooo.il/' bmc.sby > ooo.sby
  sby -f ooo.sby > ooo.log 2>&1

  cat > simret_dut.v <<'VEOF'
module dut(input clk, output start, output [3:0] din, output rsp, output [3:0] dout);
  reg [2:0] c = 0;
  always @(posedge clk) c <= c + 3'd1;
  // c=0,1: two starts with din=7; c=2: rsp&dout=7 retires both; c=3,4: two new starts
  assign start = (c == 3'd0) || (c == 3'd1) || (c == 3'd3) || (c == 3'd4);
  assign din = (c <= 3'd1) ? 4'd7 : ((c == 3'd3) ? 4'd3 : 4'd4);
  assign rsp = (c == 3'd2) || (c == 3'd5) || (c == 3'd6);
  assign dout = (c == 3'd2) ? 4'd7 : ((c == 3'd5) ? 4'd4 : 4'd3);
endmodule
module sby_top(input clk);
  wire start, rsp; wire [3:0] din, dout;
  dut u_dut(.clk(clk),.start(start),.din(din),.rsp(rsp),.dout(dout));
  chk_formal u_mon(.CLK(clk),.start(start),.din(din),.rsp(rsp),.dout(dout),.formal_fail_0());
endmodule
VEOF
  yosys -q -p "read_verilog simret_dut.v; read_rtlil mon2.il; hierarchy -top sby_top; proc; flatten; opt; write_rtlil simret.il"
  sed 's/design.il/simret.il/' bmc.sby > simret.sby
  sby -f simret.sby > simret.log 2>&1

  # 2. Pass S bounded-range suffix ##[1:2] done must use property semantics
  #    (succeed on first match at +1 without failing at +2).
  cat > sfxrng.sv <<'SVEOF'
module sfxrng(input bit clk, input bit en, input bit [3:0] din,
              input bit [3:0] dout, input bit done);
  property p;
    bit [3:0] v;
    @(posedge clk) (en, v = din) ##1 (dout == v) ##[1:2] done;
  endproperty
  a0: assert property (p);
endmodule
SVEOF
  nvc -a --no-save sfxrng.sv --emit-formal-rtlil=sfxrng_mon.il sfxrng
  cat > sfxrng_top.v <<'VEOF'
module sby_top(input clk);
  reg [2:0] c = 0;
  always @(posedge clk) c <= c + 3'd1;
  wire done = (c != 3'd3);
  sfxrng_formal u_mon(.clk(clk),.en(1'b1),.din(4'd5),.dout(4'd5),.done(done),.formal_fail_0());
endmodule
VEOF
  yosys -q -p "read_rtlil sfxrng_mon.il; read_verilog sfxrng_top.v; hierarchy -top sby_top; proc; flatten; opt; write_rtlil sfxrng.il"
  sed 's/design.il/sfxrng.il/' bmc.sby > sfxrng.sby
  sby -f sfxrng.sby > sfxrng.log 2>&1

  # 3. Unbounded repeat [*0:$] and non-consecutive [=1] ##1 ok in LV core.
  cat > rep_nc.sv <<'SVEOF'
module rep_nc(input bit clk, input bit start, input bit [3:0] din,
              input bit [3:0] dout, input bit ok);
  property p_rep;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##1 (dout != v)[*0:$] ##1 (dout == v);
  endproperty
  property p_nc;
    bit [3:0] v;
    @(posedge clk) (start, v = din) |-> ##1 (dout == v)[=1] ##1 ok;
  endproperty
  a0: assert property (p_rep);
  a1: assert property (p_nc);
endmodule
SVEOF
  nvc -a --no-save rep_nc.sv --emit-formal-rtlil=rep_nc_mon.il rep_nc
  cat > rep_nc_top.v <<'VEOF'
module sby_top(input clk);
  reg [2:0] c = 0;
  always @(posedge clk) c <= c + 3'd1;
  wire start = (c == 3'd0);
  wire [3:0] dout = (c == 3'd3) ? 4'd5 : 4'd0;
  wire ok = (c == 3'd5);
  rep_nc_formal u_mon(.clk(clk),.start(start),.din(4'd5),.dout(dout),.ok(ok),.formal_fail_0(),.formal_fail_1());
endmodule
VEOF
  yosys -q -p "read_rtlil rep_nc_mon.il; read_verilog rep_nc_top.v; hierarchy -top sby_top; proc; flatten; opt; write_rtlil rep_nc.il"
  sed 's/design.il/rep_nc.il/' bmc.sby > rep_nc.sby
  sby -f rep_nc.sby > rep_nc.log 2>&1

  # 4. Followed-by #-# must fail when LV antecedent is false.
  cat > follow.sv <<'SVEOF'
module follow(input bit clk, input bit req, input bit [3:0] din, input bit ok);
  property p;
    bit [3:0] x;
    @(posedge clk) (req, x = din) #-# ok;
  endproperty
  a0: assert property (p);
endmodule
SVEOF
  nvc -a --no-save follow.sv --emit-formal-rtlil=follow_mon.il follow
  cat > follow_top.v <<'VEOF'
module sby_top(input clk);
  follow_formal u_mon(.clk(clk),.req(1'b0),.din(4'd0),.ok(1'b1),.formal_fail_0());
endmodule
VEOF
  yosys -q -p "read_rtlil follow_mon.il; read_verilog follow_top.v; hierarchy -top sby_top; proc; flatten; opt; write_rtlil follow.il"
  sed 's/design.il/follow.il/' bmc.sby > follow.sby
  if sby -f follow.sby > follow.log 2>&1; then
    echo "expected #-# assertion to fail when antecedent is false"
    exit 1
  fi
  grep -q 'sva_0_assert' follow.log

  # 5. disable iff active must clear pool slots and never trigger overflow.
  cat > dis.sv <<'SVEOF'
module dis(input bit clk, input bit rst, input bit start,
           input bit [3:0] din, input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) disable iff (rst) (start, v = din) |-> ##[1:$] (rsp && dout == v);
  endproperty
  a0: assert property (p);
endmodule
SVEOF
  nvc -a --no-save dis.sv --formal-lv-slots=2 --emit-formal-rtlil=dis_mon.il dis
  cat > dis_top.v <<'VEOF'
module sby_top(input clk);
  reg [2:0] c = 0;
  always @(posedge clk) c <= c + 3'd1;
  // c=0,1: fill both slots; c=2: rst clears both; c=3,4: fill both again -> PASS
  wire rst = (c == 3'd2);
  wire start = (c == 3'd0) || (c == 3'd1) || (c == 3'd3) || (c == 3'd4);
  dis_formal u_mon(.clk(clk),.rst(rst),.start(start),.din(4'd5),.rsp(1'b0),.dout(4'd0),.formal_fail_0());
endmodule
VEOF
  yosys -q -p "read_rtlil dis_mon.il; read_verilog dis_top.v; hierarchy -top sby_top; proc; flatten; opt; write_rtlil dis.il"
  sed 's/design.il/dis.il/' bmc.sby > dis.sby
  sby -f dis.sby > dis.log 2>&1
fi

# Additional static checks: V3 exact fixed-delay, LHS goto [->1], Pass S sampled
# functions, and LHS [=1] without first_match rejected with sorry.
for top in fv_v3_fixed fv_lhs_goto fv_sampled_split; do
  nvc -a --no-save $TESTDIR/regress/formallvar2.sv --emit-formal-rtlil=$top.il $top
  if grep -q 'cell \$anyseq \|cell \$anyconst ' $top.il; then
    echo "$top uses \$anyseq/\$anyconst"
    exit 1
  fi
done
grep -q 'cell \$assert \\lv_pool_overflow_0' fv_v3_fixed.il
grep -q 'cell \$assert \\lv_pool_overflow_0' fv_lhs_goto.il

cat > bad_lhs_nc.sv <<'SVEOF'
module bad_lhs_nc(input bit clk, input bit req, input bit [3:0] din,
                  input bit rsp, input bit [3:0] dout);
  property p;
    bit [3:0] v;
    @(posedge clk) (req, v = din) ##1 rsp[=1] |-> (dout == v);
  endproperty
  a0: assert property (p);
endmodule
SVEOF
if nvc -a --no-save bad_lhs_nc.sv --emit-formal-rtlil=bad_lhs_nc.il bad_lhs_nc 2>bad_lhs_nc.err; then
  echo "expected LHS [=1] without first_match to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*first_match' bad_lhs_nc.err
