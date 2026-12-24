set -x

# IEEE 1800-2017 14.11, 16.5.1, 16.7, 16.8.1, 16.9.3, 16.11, 16.12.1, 16.12.2:
# - assertion and $past clocking events cannot reference automatic variables
# - sequences/properties in clocking blocks cannot specify explicit clocks
# - sequence range lower bounds cannot be '$' or exceed upper bounds
# - typed formal arguments used in cycle delays/repetitions must be shortint/int/longint
# - disable iff is only allowed at the top level of a property
# - strong()/weak() operands must not admit an empty match
# - sequence local variables cannot be passed to ref/output/inout args in match items

cat > ok_sva_chk.sv <<'EOF'
module ok_sva_chk;
  logic clk = 0, a = 1, b = 1, rst = 0;

  sequence s_ok(shortint n);
    a ##[1:2] b ##n a;
  endsequence

  property p_ok;
    @(posedge clk) disable iff (rst) strong(a ##[0:1] b);
  endproperty

  assert property (p_ok);

  initial begin
    #1 clk = 1;
    #1 clk = 0;
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_sva_chk.sv
nvc -e ok_sva_chk
nvc -r ok_sva_chk

cat > bad_clk_auto.sv <<'EOF'
module bad_clk_auto;
  initial begin
    automatic logic p = 0;
    assert property (@(posedge p) 1'b1);
  end
endmodule
EOF
if nvc -a bad_clk_auto.sv > err1.out 2>&1; then
  echo "FAIL: automatic variable in assertion clock accepted"
  exit 1
fi
grep -q "cannot reference automatic variable" err1.out

cat > bad_past_auto.sv <<'EOF'
module bad_past_auto;
  initial begin
    automatic int b = 1;
    automatic int c = $past(b, 1, 1'b1, @b);
  end
endmodule
EOF
if nvc -a bad_past_auto.sv > err2.out 2>&1; then
  echo "FAIL: automatic variable in $past clock accepted"
  exit 1
fi
grep -q "cannot reference automatic variable" err2.out

cat > bad_cb_clk.sv <<'EOF'
module bad_cb_clk(input clk, input a);
  clocking cb @(posedge clk);
    sequence s;
      @(posedge clk) a;
    endsequence
  endclocking
endmodule
EOF
if nvc -a bad_cb_clk.sv > err3.out 2>&1; then
  echo "FAIL: explicit clock in clocking block sequence accepted"
  exit 1
fi
grep -q "cannot specify an explicit clocking event" err3.out

cat > bad_seq_rng.sv <<'EOF'
module bad_seq_rng(input clk, input a, input b);
  assert property (@(posedge clk) a ##[$:2] b);
endmodule
EOF
if nvc -a bad_seq_rng.sv > err4.out 2>&1; then
  echo "FAIL: $ lower bound in sequence delay accepted"
  exit 1
fi
grep -q "cannot be '\$'" err4.out

cat > bad_seq_order.sv <<'EOF'
module bad_seq_order(input clk, input a, input b);
  assert property (@(posedge clk) a ##[3:1] b);
endmodule
EOF
if nvc -a bad_seq_order.sv > err5.out 2>&1; then
  echo "FAIL: inverted sequence range accepted"
  exit 1
fi
grep -q "greater than upper bound" err5.out

cat > bad_seq_formal.sv <<'EOF'
module bad_seq_formal;
  sequence s(logic [31:0] y);
    1 ##y 1;
  endsequence
endmodule
EOF
if nvc -a bad_seq_formal.sv > err6.out 2>&1; then
  echo "FAIL: logic formal in sequence delay accepted"
  exit 1
fi
grep -q "shortint, int, or longint" err6.out

cat > bad_nested_disable.sv <<'EOF'
module bad_nested_disable(input clk, input rst);
  property p;
    @(posedge clk) disable iff (rst) 1'b1;
  endproperty
  property q;
    1'b1 |-> p();
  endproperty
endmodule
EOF
if nvc -a bad_nested_disable.sv > err7.out 2>&1; then
  echo "FAIL: nested disable iff property accepted"
  exit 1
fi
grep -q "disable iff is only allowed at the top level" err7.out

cat > bad_empty_strong.sv <<'EOF'
module bad_empty_strong;
  sequence s;
    1'b1[*0];
  endsequence
  property p;
    strong(s);
  endproperty
endmodule
EOF
if nvc -a bad_empty_strong.sv > err8.out 2>&1; then
  echo "FAIL: strong() of empty-matching sequence accepted"
  exit 1
fi
grep -q "must not admit an empty match" err8.out

cat > bad_match_ref.sv <<'EOF'
function automatic void f_ref(ref logic w);
endfunction
module bad_match_ref(input logic a, input logic b);
  sequence s;
    logic w;
    (a, w = b) ##1 (a, f_ref(w));
  endsequence
endmodule
EOF
if nvc -a bad_match_ref.sv > err9.out 2>&1; then
  echo "FAIL: local var passed to ref arg in match item accepted"
  exit 1
fi
grep -q "sequence match item" err9.out
