set -x

# IEEE 1800-2017 13.5.2 & 21.2.2/21.2.3, IEEE 1800-2023 ref static:
# - Non-static ref arguments cannot be referenced inside fork...join_any or
#   fork...join_none statements (only in fork block_item_declaration init).
# - Automatic variables and non-static ref arguments cannot be referenced
#   in $monitor/$strobe, while ref static arguments are allowed.

cat > ok_ref_static.sv <<'EOF'
module ok_ref_static;
  int x = 1;
  task automatic mon(ref static int r);
    $monitor("r=%0d", r);
  endtask
  function automatic void spawn(ref int a, ref static int b);
    fork
      automatic int k = a;
      begin
        if (k + b < 0) $display("neg");
      end
    join_none
  endfunction
  initial begin
    mon(x);
    spawn(x, x);
    $display("PASSED");
  end
endmodule
EOF
nvc --sv-std=2023 -a ok_ref_static.sv
nvc --sv-std=2023 -e ok_ref_static
nvc -r ok_ref_static

cat > bad_fork_ref.sv <<'EOF'
module bad_fork_ref;
  function automatic void f(ref int a);
    fork
      $display("%0d", a);
    join_none
  endfunction
endmodule
EOF
if nvc -a bad_fork_ref.sv > err1.out 2>&1; then
  echo "FAIL: non-static ref in fork...join_none unexpectedly accepted"
  exit 1
fi
grep -q "cannot reference non-static ref argument 'a'" err1.out

cat > bad_mon_ref.sv <<'EOF'
module bad_mon_ref;
  task automatic u(ref logic r);
    $monitor("r=%b", r);
  endtask
endmodule
EOF
if nvc --sv-std=2023 -a bad_mon_ref.sv > err2.out 2>&1; then
  echo "FAIL: non-static ref in \$monitor unexpectedly accepted"
  exit 1
fi
grep -q "automatic variable 'r' cannot be referenced in '\$monitor'" err2.out

cat > bad_mon_auto.sv <<'EOF'
module bad_mon_auto;
  initial begin
    automatic int i = 0;
    $monitor("%0d", i);
  end
endmodule
EOF
if nvc -a bad_mon_auto.sv > err3.out 2>&1; then
  echo "FAIL: automatic variable in \$monitor unexpectedly accepted"
  exit 1
fi
grep -q "automatic variable 'i' cannot be referenced in '\$monitor'" err3.out
