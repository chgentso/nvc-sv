set -x

# IEEE 1800-2017 6.20.1, 6.20.3, 6.20.4:
# - localparam type and body parameter type declarations must have a default.
# - A type parameter port without a default must be overridden on instantiation.

cat > ok_tp.sv <<'EOF'
module sub #(parameter type T, T VAL = 0) (output int o);
  assign o = $bits(T) + int'(VAL);
endmodule

module ok_tp;
  int o;
  sub #(.T(shortint), .VAL(16'd5)) u1 (.o(o));
  initial begin
    #1;
    if (o !== 21) $fatal(1, "o=%0d", o);
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_tp.sv
nvc -e ok_tp
nvc -r ok_tp

cat > bad_body_tp.sv <<'EOF'
module bad_body_tp;
  parameter type T;
endmodule
EOF
if nvc -a bad_body_tp.sv > err1.out 2>&1; then
  echo "FAIL: body parameter type without default unexpectedly accepted"
  exit 1
fi
grep -q "parameter type 'T' requires a default type" err1.out

cat > bad_lparam_tp.sv <<'EOF'
package bad_lparam_tp;
  localparam type T;
endpackage
EOF
if nvc -a bad_lparam_tp.sv > err2.out 2>&1; then
  echo "FAIL: localparam type without default unexpectedly accepted"
  exit 1
fi
grep -q "localparam type 'T' requires a default type" err2.out

cat > bad_unset_tp.sv <<'EOF'
module sub2 #(parameter type T) ();
endmodule

module bad_unset_tp;
  sub2 #(.T()) u1 ();
endmodule
EOF
nvc -a bad_unset_tp.sv
if nvc -e bad_unset_tp > err3.out 2>&1; then
  echo "FAIL: unset type parameter without default unexpectedly elaborated"
  exit 1
fi
grep -q "type parameter 'T' of module 'sub2' has no default" err3.out
