set -x

# IEEE 1800-2023 8.17: forwarded constructor arguments from 'default' must not
# clash with explicit argument names of the derived constructor.

cat > bad_dup1.sv <<'EOF'
class Base;
  function new(int name);
  endfunction
endclass

class Derived1 extends Base;
  function new(int name, default);
  endfunction
endclass
EOF
if nvc --sv-std=2023 -a bad_dup1.sv > dup1.out 2>&1; then
  echo "FAIL: duplicate constructor arg before default unexpectedly accepted"
  exit 1
fi
grep -q "duplicate constructor argument 'name'" dup1.out

cat > bad_dup2.sv <<'EOF'
class Base2;
  function new(int a, int b);
  endfunction
endclass

class Derived2 extends Base2;
  function new(default, int b);
  endfunction
endclass
EOF
if nvc --sv-std=2023 -a bad_dup2.sv > dup2.out 2>&1; then
  echo "FAIL: duplicate constructor arg after default unexpectedly accepted"
  exit 1
fi
grep -q "duplicate constructor argument 'b'" dup2.out
