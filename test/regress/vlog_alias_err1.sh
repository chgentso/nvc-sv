set -xe

# Negative tests for illegal net aliases (IEEE 1800-2017 10.11)

# 1. Width mismatch
cat > err_width.sv << 'EOF'
module err_width;
  wire [3:0] a;
  wire [7:0] b;
  alias a = b;
endmodule
EOF
nvc --work=w1 -a err_width.sv
if nvc --work=w1 -e err_width 2> err1.txt; then exit 1; fi
grep -q "different widths" err1.txt

# 2. Net type mismatch (wire vs wand)
cat > err_nettype1.sv << 'EOF'
module err_nettype1;
  wire a;
  wand b;
  alias a = b;
endmodule
EOF
nvc --work=w2 -a err_nettype1.sv
if nvc --work=w2 -e err_nettype1 2> err2.txt; then exit 1; fi
grep -q "same net type" err2.txt

# 3. Net type mismatch (wire vs tri0)
cat > err_nettype2.sv << 'EOF'
module err_nettype2;
  wire a;
  tri0 b;
  alias a = b;
endmodule
EOF
nvc --work=w3 -a err_nettype2.sv
if nvc --work=w3 -e err_nettype2 2> err3.txt; then exit 1; fi
grep -q "same net type" err3.txt

# 4. Variable operand
cat > err_var.sv << 'EOF'
module err_var;
  reg a;
  wire b;
  alias a = b;
endmodule
EOF
if nvc --work=w4 -a err_var.sv 2> err4.txt; then exit 1; fi
grep -q "must be a net" err4.txt

# 5. Direct self-alias
cat > err_self1.sv << 'EOF'
module err_self1;
  wire a;
  alias a = a;
endmodule
EOF
nvc --work=w5 -a err_self1.sv
if nvc --work=w5 -e err_self1 2> err5.txt; then exit 1; fi
grep -q "aliased to itself" err5.txt

# 6. Transitive self-alias
cat > err_self2.sv << 'EOF'
module err_self2;
  wire a, b;
  alias a = b;
  alias b = a;
endmodule
EOF
nvc --work=w6 -a err_self2.sv
if nvc --work=w6 -e err_self2 2> err6.txt; then exit 1; fi
grep -q "aliased to itself" err6.txt

# 7. Cross-instance self-alias via explicit alias of two ports
cat > err_self3.sv << 'EOF'
module sub(inout p, inout q);
  wire p, q;
  alias p = q;
endmodule
module err_self3;
  wire x;
  sub u(x, x);
endmodule
EOF
nvc --work=w7 -a err_self3.sv
if nvc --work=w7 -e err_self3 -r 2> err7.txt; then exit 1; fi
grep -q "aliased to itself" err7.txt

# 8. Partial width mismatch
cat > err_pwidth.sv << 'EOF'
module err_pwidth;
  wire [7:0] a, b;
  alias a[3:0] = b[2:0];
endmodule
EOF
nvc --work=w8 -a err_pwidth.sv
if nvc --work=w8 -e err_pwidth 2> err8.txt; then exit 1; fi
grep -q "different widths" err8.txt

# 9. Concat width mismatch
cat > err_cwidth.sv << 'EOF'
module err_cwidth;
  wire [3:0] a, b;
  wire [5:0] c;
  alias {a, b} = c;
endmodule
EOF
nvc --work=w9 -a err_cwidth.sv
if nvc --work=w9 -e err_cwidth 2> err9.txt; then exit 1; fi
grep -q "different widths" err9.txt

# 10. Variable inside concat
cat > err_cvar.sv << 'EOF'
module err_cvar;
  reg a;
  wire b;
  wire [1:0] c;
  alias {a, b} = c;
endmodule
EOF
if nvc --work=w10 -a err_cvar.sv 2> err10.txt; then exit 1; fi
grep -q "must be a net" err10.txt

# 11. Partial net type mismatch
cat > err_ptype.sv << 'EOF'
module err_ptype;
  wire [3:0] a;
  wand [3:0] b;
  alias a[1:0] = b[1:0];
endmodule
EOF
nvc --work=w11 -a err_ptype.sv
if nvc --work=w11 -e err_ptype 2> err11.txt; then exit 1; fi
grep -q "same net type" err11.txt

# 12. Partial self-alias
cat > err_pself1.sv << 'EOF'
module err_pself1;
  wire [3:0] a;
  alias a[2:0] = a[2:0];
endmodule
EOF
nvc --work=w12 -a err_pself1.sv
if nvc --work=w12 -e err_pself1 -r 2> err12.txt; then exit 1; fi
grep -q "aliased to itself" err12.txt

# 13. Transitive partial self-alias
cat > err_pself2.sv << 'EOF'
module err_pself2;
  wire [3:0] a, b;
  alias a[3:0] = b[3:0];
  alias b[2] = a[2];
endmodule
EOF
nvc --work=w13 -a err_pself2.sv
if nvc --work=w13 -e err_pself2 -r 2> err13.txt; then exit 1; fi
grep -q "aliased to itself" err13.txt
