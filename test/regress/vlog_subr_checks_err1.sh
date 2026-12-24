set -x

# IEEE 1800-2017 13.5.3, 35.5.5, H.7.3:
# - DPI function return type cannot be integer, time, or enum of integer/time
# - non-ANSI subroutine port declarations cannot have default values
# - function argument default values and return types cannot recursively depend on themselves

cat > ok_subr.sv <<'EOF'
module ok_subr;
  typedef enum int { E0, E1 } e_int;
  import "DPI-C" function e_int ok_dpi_enum();
  function automatic int add(int a, int b = 2);
    return a + b;
  endfunction
  initial begin
    if (add(3) !== 5)
      $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_subr.sv
nvc -e ok_subr
nvc -r ok_subr

cat > bad_dpi_ret.sv <<'EOF'
module bad_dpi_ret;
  import "DPI-C" function integer f1();
endmodule
EOF
if nvc -a bad_dpi_ret.sv > err1.out 2>&1; then
  echo "FAIL: DPI integer return type accepted"
  exit 1
fi
grep -q "not a valid return type for DPI" err1.out

cat > bad_dpi_enum.sv <<'EOF'
module bad_dpi_enum;
  typedef enum integer { A, B } e_t;
  import "DPI-C" function e_t f1();
endmodule
EOF
if nvc -a bad_dpi_enum.sv > err2.out 2>&1; then
  echo "FAIL: DPI enum integer return type accepted"
  exit 1
fi
grep -q "not a valid return type for DPI" err2.out

cat > bad_nonansi_def.sv <<'EOF'
function int bad_fn;
  input int a = 1;
  return a;
endfunction
EOF
if nvc -a bad_nonansi_def.sv > err3.out 2>&1; then
  echo "FAIL: non-ANSI subroutine default accepted"
  exit 1
fi
grep -q "non-ANSI subroutine port" err3.out

cat > bad_rec_def.sv <<'EOF'
function int rec_fn(int a, int b = rec_fn(1,));
  return a + b;
endfunction
EOF
if nvc -a bad_rec_def.sv > err4.out 2>&1; then
  echo "FAIL: recursive default arg accepted"
  exit 1
fi
grep -q "recursively depends" err4.out

cat > bad_ret_cycle.sv <<'EOF'
module bad_ret_cycle;
  localparam int a = f();
  function logic [a-1:0] f();
    return 1;
  endfunction
endmodule
EOF
if nvc -a bad_ret_cycle.sv > err5.out 2>&1; then
  echo "FAIL: cyclic function return type accepted"
  exit 1
fi
grep -q "recursively depends" err5.out
