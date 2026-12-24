set -x

# IEEE 1800-2017 20.11, 26.2; IEEE 1800-2023 13.4.3:
# - elaboration $error / $fatal fails elaboration (only in active branches)
# - elaboration system task arguments must be constant expressions
# - net declarations in packages cannot have assignments
# - $fatal inside a constant function fails elaboration

cat > ok_elab_task.sv <<'EOF'
module ok_elab_task;
  localparam int P = 1;
  if (P == 1)
    $info("ok param=%0d", P);
  else
    $error("unreachable");

  initial $display("PASSED");
endmodule
EOF
nvc -a ok_elab_task.sv
nvc -e ok_elab_task
nvc -r ok_elab_task

cat > bad_elab_err.sv <<'EOF'
module bad_elab_err;
  $error("fail at elab");
endmodule
EOF
nvc -a bad_elab_err.sv
if nvc -e bad_elab_err > err1.out 2>&1; then
  echo "FAIL: elaboration $error accepted"
  exit 1
fi
grep -q "elaboration \$error task encountered" err1.out

cat > bad_elab_nonconst.sv <<'EOF'
module bad_elab_nonconst;
  int x = 1;
  $info("x=%0d", x);
endmodule
EOF
if nvc -a bad_elab_nonconst.sv > err2.out 2>&1; then
  echo "FAIL: non-const arg to elaboration task accepted"
  exit 1
fi
grep -q "must be a constant expression" err2.out

cat > bad_pkg_net.sv <<'EOF'
package bad_pkg_net;
  wire w = 1'b1;
endpackage
EOF
if nvc -a bad_pkg_net.sv > err3.out 2>&1; then
  echo "FAIL: net initializer in package accepted"
  exit 1
fi
grep -q "net declarations in packages cannot have assignments" err3.out

cat > bad_const_fatal.sv <<'EOF'
module bad_const_fatal;
  function automatic int check_p(int v);
    if (v < 0)
      $fatal(1, "negative");
    return v;
  endfunction
  localparam int P = check_p(-1);
endmodule
EOF
if nvc -a bad_const_fatal.sv > err4.out 2>&1; then
  echo "FAIL: $fatal in constant function accepted"
  exit 1
fi
grep -q "fatal encountered during elaboration" err4.out
