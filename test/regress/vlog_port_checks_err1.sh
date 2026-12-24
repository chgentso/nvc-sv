set -x

# IEEE 1800-2017 23.2.2.3, 23.3.2, 23.3.2.4, 23.3.3.6, 25.5:
# - variable ports cannot have direction inout; ref ports cannot be nets
# - ref ports cannot be left unconnected
# - generic interface ports cannot use wildcard .* connections
# - interconnect ports must be connected to nets
# - modport connections must match the port's required modport

cat > ok_ports.sv <<'EOF'
interface bus_if;
  wire a, b;
  modport m(input a);
  modport n(input b);
endinterface

module sub_mp(bus_if.m p);
endmodule

module sub_ref(ref int x);
  initial x = 7;
endmodule

module ok_ports;
  bus_if b();
  sub_mp u1(b.m);
  int v;
  sub_ref u2(v);
  initial begin
    #1;
    if (v !== 7)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_ports.sv
nvc -e ok_ports
nvc -r ok_ports

cat > bad_inout_var.sv <<'EOF'
module bad_inout_var(inout var logic x);
endmodule
EOF
if nvc -a bad_inout_var.sv > err1.out 2>&1; then
  echo "FAIL: inout var port accepted"
  exit 1
fi
grep -q "cannot have direction 'inout'" err1.out

cat > bad_ref_unconn.sv <<'EOF'
module sub(ref int r);
endmodule
module bad_ref_unconn;
  sub u();
endmodule
EOF
nvc -a bad_ref_unconn.sv
if nvc -e bad_ref_unconn > err2.out 2>&1; then
  echo "FAIL: unconnected ref port accepted"
  exit 1
fi
grep -q "cannot be left unconnected" err2.out

cat > bad_wild_iface.sv <<'EOF'
interface I; endinterface
module sub(interface a); endmodule
module bad_wild_iface;
  I a();
  sub u(.*);
endmodule
EOF
nvc -a bad_wild_iface.sv
if nvc -e bad_wild_iface > err3.out 2>&1; then
  echo "FAIL: wildcard connection to generic interface port accepted"
  exit 1
fi
grep -q "wildcard connection" err3.out

cat > bad_ic_var.sv <<'EOF'
module sub(input interconnect a); endmodule
module bad_ic_var;
  logic a;
  sub u(.a(a));
endmodule
EOF
nvc -a bad_ic_var.sv
if nvc -e bad_ic_var > err4.out 2>&1; then
  echo "FAIL: variable connected to interconnect port accepted"
  exit 1
fi
grep -q "interconnect port" err4.out

cat > bad_mp_mismatch.sv <<'EOF'
interface I;
  wire a, b;
  modport m(input a);
  modport n(input b);
endinterface
module sub_n(I.n p); endmodule
module sub_m(I.m p);
  sub_n u(p);
endmodule
module bad_mp_mismatch;
  I i();
  sub_m u(i);
endmodule
EOF
nvc -a bad_mp_mismatch.sv
if nvc -e bad_mp_mismatch > err5.out 2>&1; then
  echo "FAIL: modport mismatch connection accepted"
  exit 1
fi
grep -q "cannot connect modport" err5.out
