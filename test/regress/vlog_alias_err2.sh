set -xe

# Negative and resolution tests for partial net aliases and port-alias net types (IEEE 1800-2017 10.11, 23.3.3.7)

# 1. Partial net type mismatch
cat > err_ptype.sv << 'EOF'
module err_ptype;
  wire [3:0] a;
  wand [3:0] b;
  alias a[1:0] = b[1:0];
endmodule
EOF

# 2. Partial self-alias
cat > err_pself1.sv << 'EOF'
module err_pself1;
  wire [3:0] a;
  alias a[2:0] = a[2:0];
endmodule
EOF

# 3. Transitive partial self-alias
cat > err_pself2.sv << 'EOF'
module err_pself2;
  wire [3:0] a, b;
  alias a[3:0] = b[3:0];
  alias b[2] = a[2];
endmodule
EOF

# 4. Overlapping cyclic partial self-alias
cat > err_pself3.sv << 'EOF'
module err_pself3;
  wire [3:0] a;
  alias a[3:1] = {a[2:1], a[3]};
endmodule
EOF

# 5. Positive: port-expression jumper on the same net is legal (IEEE 1800 23.2.2.1/23.3.3)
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

# 6. Positive: different net types on actuals of aliased wire ports follow
#    IEEE 1800 23.3.3.7 Table 23-1 (wire + wand -> wand)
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

# 7. Incompatible wand + wor merged through port connections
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

# 8. User-defined nettype partial alias diagnostic (should not say "must be a net")
cat > err_udnt.sv << 'EOF'
module err_udnt;
  nettype logic [3:0] mynet_t;
  mynet_t a;
  wire [1:0] b;
  alias a[1:0] = b;
endmodule
EOF

# Analyse all syntax/sem-valid test modules in one invocation
nvc -a err_ptype.sv err_pself1.sv err_pself2.sv err_pself3.sv \
    ok_portexpr_same.sv ok_port_nettype.sv err_wand_wor.sv

if nvc -e err_ptype 2> err1.txt; then exit 1; fi
grep -q "same net type" err1.txt

if nvc -e err_pself1 2> err2.txt; then exit 1; fi
grep -q "aliased to itself" err2.txt

if nvc -e err_pself2 2> err3.txt; then exit 1; fi
grep -q "aliased to itself" err3.txt

if nvc -e err_pself3 2> err4.txt; then exit 1; fi
grep -q "aliased to itself" err4.txt

nvc -e ok_portexpr_same -r 2>&1 | grep -q "OK_SAME"
nvc -e ok_port_nettype -r 2>&1 | grep -q "OK_NETTYPE"

if nvc -e err_wand_wor -r 2> err5.txt; then exit 1; fi
grep -q "incompatible wand and wor" err5.txt

if nvc --work=w8 -a err_udnt.sv 2> err6.txt; then exit 1; fi
grep -q "user-defined nettype" err6.txt
