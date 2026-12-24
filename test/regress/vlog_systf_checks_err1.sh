set -x

# IEEE 1800-2017 11.2, 20.6.2, 20.11, 20.15, 20.17, 21.3, 21.4, 32, Annex G:
# - $bits rejects unpacked unions and unpacked structs with real members
# - $isunbounded expects 1 argument
# - $deposit expects 2 compatible arguments
# - PLA tasks validate argument count, memory/in/out types, and variable output
# - $countdrivers expects a scalar net or bit-select of a net
# - $random/$dist_* seeds must be assignable variables
# - $sreadmemb/$sreadmemh require an unpacked memory first argument
# - $fread rejects unpacked struct/union targets
# - $coverage_control 4th argument must be string or scope
# - $assertcontrol/$assertoff reject invalid empty args and seq/prop/let targets
# - $sdf_annotate validates file, module instance, and string arguments
# - array query functions reject scalar/hierarchical instances
# - system calls/methods with output/inout args are disallowed in non-procedural contexts
# - user code cannot redeclare built-in package std
# - non-constant system functions ($urandom) mark enclosing functions non-constant

cat > ok_systf.sv <<'EOF'
module ok_systf;
  wire integer w1 = $random;
  int w2;
  assign w2 = $random();

  int seed = 1;
  int r;
  typedef struct packed { logic [3:0] a; logic [3:0] b; } ps_t;

  initial begin
    if ($bits(ps_t) != 8)
      $fatal(1, "bits mismatch");
    r = $random(seed);
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_systf.sv
nvc -e ok_systf
nvc -r ok_systf

cat > ok_countdrv.sv <<'EOF'
module ok_countdrv;
  wire s;
  wire [3:0] v;
  bit w3, w4;
  assign w3 = $countdrivers(s);
  initial w4 = $countdrivers(v[1]);
endmodule
EOF
nvc -a ok_countdrv.sv

cat > bad_bits_union.sv <<'EOF'
module bad_bits_union;
  struct { int a; real b; } st;
  union { int a; real b; } u;
  int n = $bits(st);
  int m = $bits(u);
endmodule
EOF
if nvc -a bad_bits_union.sv > err1.out 2>&1; then
  echo "FAIL: $bits of unpacked union accepted"
  exit 1
fi
grep -q "bit-stream type" err1.out

cat > bad_isunbounded.sv <<'EOF'
module bad_isunbounded;
  bit b;
  initial b = $isunbounded();
endmodule
EOF
if nvc -a bad_isunbounded.sv > err2.out 2>&1; then
  echo "FAIL: 0-arg $isunbounded accepted"
  exit 1
fi
grep -q "requires 1 argument" err2.out

cat > bad_deposit.sv <<'EOF'
module bad_deposit;
  reg [7:0] r;
  initial $deposit(r);
endmodule
EOF
if nvc -a bad_deposit.sv > err3.out 2>&1; then
  echo "FAIL: 1-arg $deposit accepted"
  exit 1
fi
grep -q "requires 2 arguments" err3.out

cat > bad_pla.sv <<'EOF'
module bad_pla;
  logic [0:3] mem[0:1];
  logic [0:3] in;
  wire [0:1] w;
  initial $async$and$array(mem, in, w);
endmodule
EOF
if nvc -a bad_pla.sv > err4.out 2>&1; then
  echo "FAIL: wire output to PLA task accepted"
  exit 1
fi
grep -q "cannot be assigned in a procedural" err4.out

cat > bad_countdrv.sv <<'EOF'
module bad_countdrv;
  logic [3:0] lv;
  bit b;
  initial b = $countdrivers(lv[0]);
endmodule
EOF
if nvc -a bad_countdrv.sv > err5.out 2>&1; then
  echo "FAIL: variable in $countdrivers accepted"
  exit 1
fi
grep -q "scalar net or bit-select of a net" err5.out

cat > bad_seed.sv <<'EOF'
module bad_seed;
  int j;
  initial j = $dist_uniform(5, 1, 2);
endmodule
EOF
if nvc -a bad_seed.sv > err6.out 2>&1; then
  echo "FAIL: literal seed in $dist_uniform accepted"
  exit 1
fi
grep -q "cannot be assigned" err6.out

cat > bad_sreadmem.sv <<'EOF'
module bad_sreadmem;
  logic [7:0] v;
  initial $sreadmemb(v, 0, 1, "01");
endmodule
EOF
if nvc -a bad_sreadmem.sv > err7.out 2>&1; then
  echo "FAIL: non-memory in $sreadmemb accepted"
  exit 1
fi
grep -q "unpacked memory array" err7.out

cat > bad_fread.sv <<'EOF'
module bad_fread;
  typedef struct { int a; } us_t;
  us_t u;
  int fd, n;
  initial n = $fread(u, fd);
endmodule
EOF
if nvc -a bad_fread.sv > err8.out 2>&1; then
  echo "FAIL: unpacked struct in $fread accepted"
  exit 1
fi
grep -q "unpacked struct or union" err8.out

cat > bad_covctrl.sv <<'EOF'
module bad_covctrl;
  int x, r;
  initial r = $coverage_control(0, 0, 0, x);
endmodule
EOF
if nvc -a bad_covctrl.sv > err9.out 2>&1; then
  echo "FAIL: int 4th arg in $coverage_control accepted"
  exit 1
fi
grep -q "string or hierarchy scope" err9.out

cat > bad_assertctl.sv <<'EOF'
module bad_assertctl;
  logic a;
  sequence sq; a; endsequence
  initial $assertoff(0, sq);
endmodule
EOF
if nvc -a bad_assertctl.sv > err10.out 2>&1; then
  echo "FAIL: sequence in $assertoff accepted"
  exit 1
fi
grep -q "sequence, property, or let" err10.out

cat > bad_sdf.sv <<'EOF'
module bad_sdf;
  initial $sdf_annotate("a.sdf", 123);
endmodule
EOF
if nvc -a bad_sdf.sv > err11.out 2>&1; then
  echo "FAIL: int 2nd arg in $sdf_annotate accepted"
  exit 1
fi
grep -q "module instance" err11.out

cat > bad_nonproc_out.sv <<'EOF'
module bad_nonproc_out;
  int s, x;
  assign x = $random(s);
endmodule
EOF
if nvc -a bad_nonproc_out.sv > err12.out 2>&1; then
  echo "FAIL: $random(s) in continuous assign accepted"
  exit 1
fi
grep -q "outside a procedural context" err12.out

cat > bad_pkg_std.sv <<'EOF'
package std;
endpackage
EOF
if nvc -a bad_pkg_std.sv > err13.out 2>&1; then
  echo "FAIL: package std redeclaration accepted"
  exit 1
fi
grep -q "built-in package 'std'" err13.out

cat > bad_const_urand.sv <<'EOF'
module bad_const_urand;
  function automatic int f();
    return $urandom();
  endfunction
  localparam int P = f();
endmodule
EOF
if nvc -a bad_const_urand.sv > err14.out 2>&1; then
  echo "FAIL: $urandom in constant function accepted"
  exit 1
fi
grep -q "constant" err14.out
