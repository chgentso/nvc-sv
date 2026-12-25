set -xe

pwd
which nvc

# Procedural concurrent assertions: if/else-if/else, case/casez/default,
# named-property local variables, async reset sensitivity and clock iff
nvc -a $TESTDIR/regress/formalproc1.sv --emit-formal-rtlil=formalproc1.il formalproc1
grep -q '^module \\formalproc1_formal' formalproc1.il
test "$(grep -c '^  cell \$assert ' formalproc1.il)" = 10
test "$(grep -c '^  cell \$cover ' formalproc1.il)" = 1
grep -q 'sva_lv_' formalproc1.il

# default disable iff applies to hoisted procedural assertions
cat > defdis.sv <<'SVEOF'
module defdis(input bit clk, input bit rst_n, input bit a, input bit b, input bit c);
  default disable iff (!rst_n);
  always @(posedge clk) begin
    if (a) begin
      a1: assert property (b |-> c);
    end
  end
endmodule
SVEOF
nvc -a --no-save defdis.sv --emit-formal-rtlil=defdis.il defdis
grep -q '^module \\defdis_formal' defdis.il
test "$(grep -c '^  cell \$assert ' defdis.il)" = 1

# Unsupported procedural contexts give a clean sorry
cat > loop.sv <<'SVEOF'
module loop(input bit clk, input bit a, input bit b);
  always @(posedge clk) begin
    for (int i = 0; i < 2; i++) begin
      a1: assert property (a |-> b);
    end
  end
endmodule
SVEOF
if nvc -a --no-save loop.sv --emit-formal-rtlil=loop.il loop 2>loop.err; then
  echo "expected procedural assertion in loop to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*procedural concurrent assertion' loop.err

cat > dyn.sv <<'SVEOF'
module dyn(input bit clk, input bit a, input bit b);
  always @(posedge clk) begin
    int x;
    x = a;
    if (x) begin
      a1: assert property (a |-> b);
    end
  end
endmodule
SVEOF
if nvc -a --no-save dyn.sv --emit-formal-rtlil=dyn.il dyn 2>dyn.err; then
  echo "expected procedural assertion with automatic local to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*procedural concurrent assertion' dyn.err

cat > diffclk.sv <<'SVEOF'
module diffclk(input bit clk, input bit a, input bit b);
  always @(posedge clk) begin
    a1: assert property (@(negedge clk) a |-> b);
  end
endmodule
SVEOF
if nvc -a --no-save diffclk.sv --emit-formal-rtlil=diffclk.il diffclk 2>diffclk.err; then
  echo "expected procedural assertion with different explicit clock to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*procedural concurrent assertion' diffclk.err

cat > defclk_comb.sv <<'SVEOF'
module defclk_comb(input bit clk, input bit a, input bit b);
  default clocking cb @(posedge clk); endclocking
  always @(a or b) begin
    if (a) a1: assert property (b);
  end
endmodule
SVEOF
if nvc -a --no-save defclk_comb.sv --emit-formal-rtlil=defclk_comb.il defclk_comb 2>defclk_comb.err; then
  echo "expected level-sensitive always under default clocking to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*procedural concurrent assertion' defclk_comb.err

cat > casez_x.sv <<'SVEOF'
module casez_x(input bit clk, input bit [1:0] sel, input bit a);
  always @(posedge clk) begin
    casez (sel)
      2'b0x: a1: assert property (a);
    endcase
  end
endmodule
SVEOF
if nvc -a --no-save casez_x.sv --emit-formal-rtlil=casez_x.il casez_x 2>casez_x.err; then
  echo "expected casez item with x literal to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*procedural concurrent assertion' casez_x.err

cat > bassign_delay.sv <<'SVEOF'
module bassign_delay(input bit clk, input bit a, input bit b);
  bit q;
  always @(posedge clk) begin
    q = #1 a;
    if (q) a1: assert property (b);
  end
endmodule
SVEOF
if nvc -a --no-save bassign_delay.sv --emit-formal-rtlil=bassign_delay.il bassign_delay 2>bassign_delay.err; then
  echo "expected blocking intra-assignment delay to fail with sorry"
  exit 1
fi
grep -qi 'sorry.*procedural concurrent assertion' bassign_delay.err

# Simulation follows the same extracted path guards
cat > simproc.sv <<'SVEOF'
module top;
  logic clk = 0, a = 0, b = 0, en = 0, sel = 0;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    if (en) begin
      a1: assert property (a |-> b) else $display("FAIL a1");
    end else begin
      a2: assert property (!a |-> b) else $display("FAIL a2");
    end
    case (sel)
      0: begin a3: assert property (a) else $display("FAIL a3"); end
      1: begin a4: assert property (b) else $display("FAIL a4"); end
      default: begin a5: assert property (a && b) else $display("FAIL a5"); end
    endcase
  end
  initial begin
    #12 a = 1; b = 0; en = 1; sel = 0;
    #10 a = 0; b = 1; en = 0; sel = 1;
    #10 a = 1; b = 1; en = 1; sel = 2;
    #10 $finish;
  end
endmodule
SVEOF
nvc -a --no-save simproc.sv -e top -r > simproc.out 2>&1
test "$(grep -c '^FAIL' simproc.out)" = 3
grep -q '^FAIL a1$' simproc.out
grep -q '^FAIL a2$' simproc.out
grep -q '^FAIL a3$' simproc.out
