set -xe

# Front-end crash-fuzzer 6-pack regression test

# (a) Constant function with infinite loop hits iteration limit cleanly
cat >a_loop.sv <<'EOT'
module a_loop;
  function automatic int f();
    int i;
    for (i = 0; ; i = i + 'z) ;
    return i;
  endfunction
  localparam int P = f();
  initial $display(P);
endmodule
EOT

if nvc -a a_loop.sv >a_loop.out 2>&1; then
  cat a_loop.out
  exit 1
fi
grep -q "constant evaluation exceeded iteration limit" a_loop.out

# (b) Real operand in concatenation reports clean semantic error
cat >b_real.sv <<'EOT'
module b_real;
  reg [32:0] a = {1.0};
  initial $display(a);
endmodule
EOT

if nvc -a b_real.sv >b_real.out 2>&1; then
  cat b_real.out
  exit 1
fi
grep -q "real operand is not allowed in concatenation" b_real.out

# (c) Unused event formal of a checker bound to an edge expression
cat >c_chk.sv <<'EOT'
checker c(event e);
endchecker
module c_chk;
  logic x = 0;
  c c1(posedge x);
  initial $display("C_PASSED");
endmodule
EOT

nvc -a c_chk.sv
nvc -e c_chk
nvc -r c_chk | tee c_chk.out
grep -q "C_PASSED" c_chk.out

# (d) String result of $typename or $sformatf in arithmetic reports clean error
cat >d_str.sv <<'EOT'
module d_str;
  int x;
  initial begin
    x = $typename(x) + 1;
    x = $sformatf("%d", 5) * 2;
    $display(x);
  end
endmodule
EOT

if nvc -a d_str.sv >d_str.out 2>&1; then
  cat d_str.out
  exit 1
fi
grep -q "invalid operands for binary expression" d_str.out

# (e) Non-ANSI output port variable reading a net of the module in its init
cat >e_port.sv <<'EOT'
module e_port(bar);
  output bar;
  wire foo = 1;
  logic bar = foo;
  initial #1 begin
    if (bar === 1'b1) $display("E_PASSED");
    else $display("E_FAILED %b", bar);
  end
endmodule
EOT

nvc -a e_port.sv
nvc -e e_port
nvc -r e_port | tee e_port.out
grep -q "E_PASSED" e_port.out

# (f) Class specialised with parameters taken from an interface port
cat >f_cls.sv <<'EOT'
interface ifc #(parameter int W = 4);
  logic [W-1:0] d;
endinterface
class C #(parameter int N = 1);
  bit [N-1:0] v;
  static int s = N;
endclass
module m(ifc i);
  C #(i.W) obj;
  initial begin
    obj = new;
    if ($bits(obj.v) == 8 && C#(i.W)::s == 8) $display("F_PASSED");
    else $display("F_FAILED %0d %0d", $bits(obj.v), C#(i.W)::s);
  end
endmodule
module f_cls;
  ifc #(8) i();
  m u(i);
endmodule
EOT

nvc -a f_cls.sv
nvc -e f_cls
nvc -r f_cls | tee f_cls.out
grep -q "F_PASSED" f_cls.out
