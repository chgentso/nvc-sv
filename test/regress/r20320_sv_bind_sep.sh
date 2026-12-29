set -xe

# Regression test for R24-3:
# Named port connection using an identifier actual in a top-level `bind`
# analyzed in a separate invocation (where current_module == module_root == NULL)
# must not SIGSEGV in coerce_implicit_net.

cat > mods.sv <<'SVEOF'
module chk(input logic x);
  initial begin
    #1;
    if (x !== 1'b1) $fatal(1, "expected x=1, got %b", x);
    $display("CHK_OK x=%b", x);
  end
endmodule

module dut(input logic a);
endmodule

module tb;
  logic a = 1'b1;
  dut u_dut(.a(a));
  initial #2 $finish;
endmodule
SVEOF

cat > b.sv <<'SVEOF'
bind dut chk c(.x(a));
SVEOF

nvc -a mods.sv
nvc -a b.sv
nvc -e tb -r > run.out 2>&1
grep -q "CHK_OK x=1" run.out

# Also check bind with empty/missing actual in separate invocation
cat > b2.sv <<'SVEOF'
bind dut chk c2(.x());
SVEOF

nvc -a b2.sv
