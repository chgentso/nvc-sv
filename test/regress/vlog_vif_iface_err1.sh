set -x

# IEEE 1800-2017 25.3 & 25.9:
# - virtual interfaces cannot be interface items or untagged union members
# - interface with interface ports cannot be used in a virtual interface
# - modules and primitives cannot be instantiated inside an interface
# - two interface instances cannot be compared directly
# - virtual interfaces with different parameter specializations are incompatible

cat > ok_vif.sv <<'EOF'
interface bus_if #(parameter int W = 8);
  logic [W-1:0] data;
endinterface

module ok_vif;
  bus_if #(8) b1();
  virtual bus_if #(8) v1, v2;
  initial begin
    v1 = b1;
    v2 = v1;
    if (v1 != b1 || v1 != v2)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_vif.sv
nvc -e ok_vif
nvc -r ok_vif

cat > bad_vif_item.sv <<'EOF'
interface I;
  virtual I self_vif;
endinterface
EOF
if nvc -a bad_vif_item.sv > err1.out 2>&1; then
  echo "FAIL: virtual interface item inside interface accepted"
  exit 1
fi
grep -q "interface item" err1.out

cat > bad_vif_port.sv <<'EOF'
interface I;
  wire w;
endinterface
interface J(I sub);
endinterface
module bad_vif_port;
  virtual J vj;
endmodule
EOF
if nvc -a bad_vif_port.sv > err2.out 2>&1; then
  echo "FAIL: virtual interface of interface with interface port accepted"
  exit 1
fi
grep -q "interface ports" err2.out

cat > bad_mod_in_iface.sv <<'EOF'
module leaf;
endmodule
interface bad_if;
  leaf u();
endinterface
module top;
  bad_if b();
endmodule
EOF
nvc -a bad_mod_in_iface.sv
if nvc -e top > err3.out 2>&1; then
  echo "FAIL: module instantiated inside interface accepted"
  exit 1
fi
grep -q "inside an interface" err3.out

cat > bad_inst_cmp.sv <<'EOF'
interface I;
  logic a;
endinterface
module bad_inst_cmp;
  I i1(), i2();
  initial begin
    if (i1 == i2) $display("bad");
  end
endmodule
EOF
if nvc -a bad_inst_cmp.sv > err4.out 2>&1; then
  echo "FAIL: direct comparison of two interface instances accepted"
  exit 1
fi
grep -q "compare two interface instances" err4.out

cat > bad_vif_param.sv <<'EOF'
interface P #(parameter int N = 1);
  logic [N-1:0] d;
endinterface
module bad_vif_param;
  virtual P #(2) v1;
  virtual P #(4) v2;
  initial v1 = v2;
endmodule
EOF
if nvc -a bad_vif_param.sv > err5.out 2>&1; then
  echo "FAIL: incompatible virtual interface specialization assignment accepted"
  exit 1
fi
grep -q "different parameter values" err5.out
