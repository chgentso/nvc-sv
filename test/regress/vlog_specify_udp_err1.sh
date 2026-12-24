set -x

# IEEE 1800-2017 29.3.6, 29.4, 30.4.4.1, 30.6, 31.5:
# - state-dependent specify path conditions cannot reference module parameters
# - pulsestyle / showcancelled targets must be output or inout ports
# - timing check event terminals must have integral type
# - timing check notifiers must be variables (not nets)
# - UDP all-'x' rows must output 'x' (or '-' when current state is 'x')
# - overlapping UDP table rows with conflicting outputs are rejected

cat > ok_spec_udp.sv <<'EOF'
primitive ok_ff(output reg q, input clk, input d);
  table
    (01) 0 : ? : 0;
    (01) 1 : ? : 1;
    (0?) ? : ? : -;
    (1?) ? : ? : -;
    ?    * : ? : -;
    x    x : x : -;
  endtable
endprimitive

module ok_spec_udp(input clk, input d, output y);
  reg ntf;
  specify
    pulsestyle_onevent y;
    if (d) (clk => y) = 1;
    $setup(d, posedge clk, 2, ntf);
  endspecify
  ok_ff u0(y, clk, d);
endmodule
EOF
nvc -a ok_spec_udp.sv
nvc -e ok_spec_udp

cat > bad_path_param.sv <<'EOF'
module bad_path_param #(parameter P = 1) (input a, output b);
  specify
    if (P) (a => b) = 1;
  endspecify
endmodule
EOF
if nvc -a bad_path_param.sv > err1.out 2>&1; then
  echo "FAIL: parameter in specify path condition accepted"
  exit 1
fi
grep -q "state-dependent path condition" err1.out

cat > bad_pulsestyle.sv <<'EOF'
module bad_pulsestyle(input a, output b);
  specify
    pulsestyle_onevent a;
  endspecify
endmodule
EOF
if nvc -a bad_pulsestyle.sv > err2.out 2>&1; then
  echo "FAIL: input port in pulsestyle accepted"
  exit 1
fi
grep -q "output or inout port" err2.out

cat > bad_tchk_real.sv <<'EOF'
module bad_tchk_real(input a);
  real r;
  specify
    $setup(posedge r, negedge a, 1);
  endspecify
endmodule
EOF
if nvc -a bad_tchk_real.sv > err3.out 2>&1; then
  echo "FAIL: real timing check terminal accepted"
  exit 1
fi
grep -q "integral type" err3.out

cat > bad_tchk_net.sv <<'EOF'
module bad_tchk_net(input d, input clk);
  wire nw;
  specify
    $setup(d, posedge clk, 5, nw);
  endspecify
endmodule
EOF
if nvc -a bad_tchk_net.sv > err4.out 2>&1; then
  echo "FAIL: net notifier in $setup accepted"
  exit 1
fi
grep -q "must be a variable" err4.out

cat > bad_udp_allx.sv <<'EOF'
primitive bad_udp_allx(output reg q, input a, input b);
  table
    x x : ? : -;
  endtable
endprimitive
EOF
if nvc -a bad_udp_allx.sv > err5.out 2>&1; then
  echo "FAIL: all-x UDP row keeping non-x state accepted"
  exit 1
fi
grep -q "all 'x' inputs" err5.out

cat > bad_udp_overlap.sv <<'EOF'
primitive bad_udp_overlap(output reg q, input clk, input d);
  table
    p ? : ? : 1;
    (x1) ? : ? : 0;
  endtable
endprimitive
EOF
if nvc -a bad_udp_overlap.sv > err6.out 2>&1; then
  echo "FAIL: overlapping UDP rows accepted"
  exit 1
fi
grep -q "overlaps with an earlier row" err6.out
