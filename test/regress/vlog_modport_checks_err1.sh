set -x

# IEEE 1800-2017 25.5 & 25.7:
# - modport simple port names must be declared before the modport
# - subroutines in modports require import/export; non-subroutines cannot use them
# - modport clocking item must reference a clocking block
# - modport port expression must only reference members of the interface
# - modport import subroutine prototype must match definition argument count

cat > ok_mp.sv <<'EOF'
interface ok_if(input logic clk);
  logic a, b;
  clocking cb @(posedge clk);
    output a;
    input b;
  endclocking
  function int add1(input int x);
    return x + 1;
  endfunction
  modport m(input a, output b, clocking cb, import function int add1(input int x));
endinterface

module ok_mp;
  logic clk = 0;
  ok_if u(clk);
  initial begin
    if (u.add1(4) !== 5)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_mp.sv
nvc -e ok_mp
nvc -r ok_mp

cat > bad_mp_order.sv <<'EOF'
interface bad_order;
  logic a;
  modport m(input a, b);
  logic b;
endinterface
EOF
if nvc -a bad_mp_order.sv > err1.out 2>&1; then
  echo "FAIL: modport referencing later signal accepted"
  exit 1
fi
grep -q "not declared in interface" err1.out

cat > bad_mp_subr.sv <<'EOF'
interface bad_subr;
  function void foo(); endfunction
  modport m(input foo);
endinterface
EOF
if nvc -a bad_mp_subr.sv > err2.out 2>&1; then
  echo "FAIL: modport input subroutine accepted"
  exit 1
fi
grep -q "import.*export" err2.out

cat > bad_mp_cb.sv <<'EOF'
interface bad_cb;
  int j;
  modport m(clocking j);
endinterface
EOF
if nvc -a bad_mp_cb.sv > err3.out 2>&1; then
  echo "FAIL: modport clocking non-clocking item accepted"
  exit 1
fi
grep -q "not a clocking block" err3.out

cat > bad_mp_ext.sv <<'EOF'
const int ext_v = 1;
interface bad_ext;
  int a;
  modport m(input .p({a, ext_v}));
endinterface
EOF
if nvc -a bad_mp_ext.sv > err4.out 2>&1; then
  echo "FAIL: modport expression referencing non-member accepted"
  exit 1
fi
grep -q "not a member of interface" err4.out

cat > bad_mp_proto.sv <<'EOF'
interface bad_proto;
  modport m(import task run(input int a, input int b, input int c));
  task run(input int x, input int y);
  endtask
endinterface
EOF
if nvc -a bad_mp_proto.sv > err5.out 2>&1; then
  echo "FAIL: mismatched modport import prototype accepted"
  exit 1
fi
grep -q "definition has 2" err5.out
