set -xe

# Duplicate DPI-C export C name with same arity but incompatible arg types
cat > dup_arg.sv <<'SVEOF'
module u1;
  export "DPI-C" function r20320_dupf;
  function int r20320_dupf(input int a);
    return a + 1;
  endfunction
endmodule
module u2;
  export "DPI-C" function r20320_dupf;
  function int r20320_dupf(input string a);
    return a.len();
  endfunction
endmodule
module dup_arg;
  u1 i1();
  u2 i2();
endmodule
SVEOF

if nvc -a dup_arg.sv -e dup_arg 2>dup_arg.err; then
  echo "expected incompatible arg-type DPI export to be rejected"
  exit 1
fi
grep -q "exported DPI subroutines named 'r20320_dupf' have different prototypes" dup_arg.err

# Duplicate DPI-C export C name with incompatible return type
cat > dup_ret.sv <<'SVEOF'
module r1;
  export "DPI-C" function r20320_dupr;
  function int r20320_dupr(input int a);
    return a;
  endfunction
endmodule
module r2;
  export "DPI-C" function r20320_dupr;
  function longint r20320_dupr(input int a);
    return a;
  endfunction
endmodule
module dup_ret;
  r1 i1();
  r2 i2();
endmodule
SVEOF

if nvc -a dup_ret.sv -e dup_ret 2>dup_ret.err; then
  echo "expected incompatible return-type DPI export to be rejected"
  exit 1
fi
grep -q "exported DPI subroutines named 'r20320_dupr' have different prototypes" dup_ret.err

# Duplicate DPI-C export C name with incompatible argument direction
cat > dup_dir.sv <<'SVEOF'
module d1;
  export "DPI-C" function r20320_dupd;
  function void r20320_dupd(input int a);
  endfunction
endmodule
module d2;
  export "DPI-C" function r20320_dupd;
  function void r20320_dupd(output int a);
    a = 1;
  endfunction
endmodule
module dup_dir;
  d1 i1();
  d2 i2();
endmodule
SVEOF

if nvc -a dup_dir.sv -e dup_dir 2>dup_dir.err; then
  echo "expected incompatible direction DPI export to be rejected"
  exit 1
fi
grep -q "exported DPI subroutines named 'r20320_dupd' have different prototypes" dup_dir.err

# Duplicate DPI-C export C name with matching prototypes succeeds
cat > dup_ok.sv <<'SVEOF'
module k1;
  export "DPI-C" function r20320_dupok;
  function int r20320_dupok(input int a);
    return a + 1;
  endfunction
endmodule
module k2;
  export "DPI-C" function r20320_dupok;
  function int r20320_dupok(input int a);
    return a + 2;
  endfunction
endmodule
module dup_ok;
  k1 i1();
  k2 i2();
  initial $display("OK");
endmodule
SVEOF

nvc -a dup_ok.sv -e dup_ok -r dup_ok
