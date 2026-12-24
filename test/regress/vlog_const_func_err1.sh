set -x

# IEEE 1800-2017 13.4.3: constant functions cannot contain fork/join blocks
# or class allocations/handles.

cat > bad_fork_const.sv <<'EOF'
module bad_fork_const;
  function automatic int f();
    int x = 1;
    fork
      x = 2;
    join_none
    return x;
  endfunction
  localparam int P = f();
endmodule
EOF
if nvc -a bad_fork_const.sv > bad1.out 2>&1; then
  echo "FAIL: fork in constant function unexpectedly accepted"
  exit 1
fi
grep -q "cannot call non-constant user function" bad1.out

cat > bad_class_const.sv <<'EOF'
class Box;
  int v;
endclass

module bad_class_const;
  function automatic int g();
    Box a = new;
    Box b = new a;
    return 0;
  endfunction
  localparam int Q = g();
endmodule
EOF
if nvc -a bad_class_const.sv > bad2.out 2>&1; then
  echo "FAIL: class allocation in constant function unexpectedly accepted"
  exit 1
fi
grep -q "cannot call non-constant user function" bad2.out
