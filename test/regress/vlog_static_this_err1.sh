set -x

# IEEE 1800-2017 8.11 / 8.15: 'this' and 'super' cannot be used in static
# class property initializers or static methods, while non-static property
# initializers may reference 'this'.

cat > ok_this_prop.sv <<'EOF'
typedef class Owner;
class Holder;
  Owner o;
  function new(Owner o);
    this.o = o;
  endfunction
endclass

class Owner;
  int id = 42;
  Holder h = new(this);
endclass

module ok_this_prop;
  initial begin
    Owner ow = new();
    if (ow.h.o.id !== 42) $fatal(1, "mismatch");
    $display("PASSED");
  end
endmodule
EOF
nvc -a ok_this_prop.sv
nvc -e ok_this_prop
nvc -r ok_this_prop

cat > bad_static_this.sv <<'EOF'
class Node;
  static Node self_ref = this;
endclass
EOF
if nvc -a bad_static_this.sv > bad1.out 2>&1; then
  echo "FAIL: this in static property initializer unexpectedly accepted"
  exit 1
fi
grep -q "cannot be referenced in a static" bad1.out

cat > bad_static_super.sv <<'EOF'
class Base;
  int x = 1;
endclass
class Sub extends Base;
  static int y = super.x;
endclass
EOF
if nvc -a bad_static_super.sv > bad2.out 2>&1; then
  echo "FAIL: super in static property initializer unexpectedly accepted"
  exit 1
fi
grep -q "cannot be referenced in a static" bad2.out
