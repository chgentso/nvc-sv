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

# 2. Net type mismatch (wire vs wand)
cat > err_nettype1.sv << 'EOF'
module err_nettype1;
  wire a;
  wand b;
  alias a = b;
endmodule
EOF

# 3. Net type mismatch (wire vs tri0)
cat > err_nettype2.sv << 'EOF'
module err_nettype2;
  wire a;
  tri0 b;
  alias a = b;
endmodule
EOF

# 4. Variable operand (analyse-time error)
cat > err_var.sv << 'EOF'
module err_var;
  reg a;
  wire b;
  alias a = b;
endmodule
EOF

# 5. Direct self-alias
cat > err_self1.sv << 'EOF'
module err_self1;
  wire a;
  alias a = a;
endmodule
EOF

# 6. Transitive self-alias
cat > err_self2.sv << 'EOF'
module err_self2;
  wire a, b;
  alias a = b;
  alias b = a;
endmodule
EOF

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

# 8. Partial width mismatch
cat > err_pwidth.sv << 'EOF'
module err_pwidth;
  wire [7:0] a, b;
  alias a[3:0] = b[2:0];
endmodule
EOF

# 9. Concat width mismatch
cat > err_cwidth.sv << 'EOF'
module err_cwidth;
  wire [3:0] a, b;
  wire [5:0] c;
  alias {a, b} = c;
endmodule
EOF

# 10. Variable inside concat (analyse-time error)
cat > err_cvar.sv << 'EOF'
module err_cvar;
  reg a;
  wire b;
  wire [1:0] c;
  alias {a, b} = c;
endmodule
EOF

# 11. Partial net type mismatch
cat > err_ptype.sv << 'EOF'
module err_ptype;
  wire [3:0] a;
  wand [3:0] b;
  alias a[1:0] = b[1:0];
endmodule
EOF

# 12. Partial self-alias
cat > err_pself1.sv << 'EOF'
module err_pself1;
  wire [3:0] a;
  alias a[2:0] = a[2:0];
endmodule
EOF

# 13. Transitive partial self-alias
cat > err_pself2.sv << 'EOF'
module err_pself2;
  wire [3:0] a, b;
  alias a[3:0] = b[3:0];
  alias b[2] = a[2];
endmodule
EOF

# 14. Overlapping cyclic partial self-alias
cat > err_pself3.sv << 'EOF'
module err_pself3;
  wire [3:0] a;
  alias a[3:1] = {a[2:1], a[3]};
endmodule
EOF

# 15. Positive: port-expression jumper on the same net is legal (IEEE 1800 23.2.2.1/23.3.3)
cat > ok_portexpr_same.sv << 'EOF'
module jmp_same(.A(w), .B(w));
  inout w;
  wire w;
endmodule
module ok_portexpr_same;
  wire x;
  assign x = 1'b1;
  jmp_same u(.A(x), .B(x));
  initial begin
    #1;
    if (x !== 1'b1) $fatal(1);
    $display("OK_SAME");
    $finish;
  end
endmodule
EOF

# 16. Positive: different net types on actuals of aliased wire ports follow
#     IEEE 1800 23.3.3.7 Table 23-1 (wire + wand -> wand)
cat > ok_port_nettype.sv << 'EOF'
module sub_nt(inout wire p, inout wire q);
  alias p = q;
endmodule
module ok_port_nettype;
  wire x;
  wand y;
  assign x = 1'b1;
  assign y = 1'b0;
  sub_nt u(.p(x), .q(y));
  initial begin
    #1;
    if (x !== 1'b0 || y !== 1'b0) $fatal(1);
    $display("OK_NETTYPE");
    $finish;
  end
endmodule
EOF

# 17. Incompatible wand + wor merged through port connections
cat > err_wand_wor.sv << 'EOF'
module jmp_ww(.A(w), .B(w));
  inout w;
  wire w;
endmodule
module err_wand_wor;
  wand x;
  wor y;
  jmp_ww u(.A(x), .B(y));
endmodule
EOF

# 18. User-defined nettype partial alias diagnostic (should not say "must be a net")
cat > err_udnt.sv << 'EOF'
module err_udnt;
  nettype logic [3:0] mynet_t;
  mynet_t a;
  wire [1:0] b;
  alias a[1:0] = b;
endmodule
EOF

# Analyse all syntax/sem-valid test modules in one invocation
nvc -a err_width.sv err_nettype1.sv err_nettype2.sv err_self1.sv err_self2.sv \
    err_self3.sv err_pwidth.sv err_cwidth.sv err_ptype.sv err_pself1.sv \
    err_pself2.sv err_pself3.sv ok_portexpr_same.sv ok_port_nettype.sv \
    err_wand_wor.sv

if nvc -e err_width 2> err1.txt; then exit 1; fi
grep -q "different widths" err1.txt

if nvc -e err_nettype1 2> err2.txt; then exit 1; fi
grep -q "same net type" err2.txt

if nvc -e err_nettype2 2> err3.txt; then exit 1; fi
grep -q "same net type" err3.txt

if nvc --work=w4 -a err_var.sv 2> err4.txt; then exit 1; fi
grep -q "must be a net" err4.txt

if nvc -e err_self1 2> err5.txt; then exit 1; fi
grep -q "aliased to itself" err5.txt

if nvc -e err_self2 2> err6.txt; then exit 1; fi
grep -q "aliased to itself" err6.txt

if nvc -e err_self3 2> err7.txt; then exit 1; fi
grep -q "aliased to itself" err7.txt

if nvc -e err_pwidth 2> err8.txt; then exit 1; fi
grep -q "different widths" err8.txt

if nvc -e err_cwidth 2> err9.txt; then exit 1; fi
grep -q "different widths" err9.txt

if nvc --work=w10 -a err_cvar.sv 2> err10.txt; then exit 1; fi
grep -q "must be a net" err10.txt

if nvc -e err_ptype 2> err11.txt; then exit 1; fi
grep -q "same net type" err11.txt

if nvc -e err_pself1 2> err12.txt; then exit 1; fi
grep -q "aliased to itself" err12.txt

if nvc -e err_pself2 2> err13.txt; then exit 1; fi
grep -q "aliased to itself" err13.txt

if nvc -e err_pself3 2> err14.txt; then exit 1; fi
grep -q "aliased to itself" err14.txt

nvc -e ok_portexpr_same -r 2>&1 | grep -q "OK_SAME"
nvc -e ok_port_nettype -r 2>&1 | grep -q "OK_NETTYPE"

if nvc -e err_wand_wor -r 2> err15.txt; then exit 1; fi
grep -q "incompatible wand and wor" err15.txt

if nvc --work=w18 -a err_udnt.sv 2> err16.txt; then exit 1; fi
grep -q "user-defined nettype" err16.txt
