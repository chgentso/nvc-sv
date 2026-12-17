set -xe

# this and super in a class method, and after errors: this outside a
# class, super in a class which is not derived and a parse error before
# them.  The method call on such a prefix crashed analysis and --scan.

cat > ok.sv <<'EOS'
package p;
class c;
  int x;
  function void f();
    this.x = 1;
    this.g();
    x = this.x + 1;
  endfunction
  function void g();
  endfunction
endclass
endpackage
EOS

cat > bad.sv <<'EOS'
class base;
  function void f();
    super.f();
  endfunction
endclass
class c2;
  int x;
  function void f();
    x = this.x + 1 +;
    this.f();
  endfunction
endclass
module m;
  initial this.f();
endmodule
EOS

nvc --std=2019 --scan ok.sv > ok.json
grep -q '"name":"WORK.P"' ok.json

nvc --std=2019 --scan bad.sv > bad.json 2> bad.err || true
grep -q '"name":"WORK.M"' bad.json
if grep -q Fatal bad.err; then exit 1; fi

nvc --std=2019 -a bad.sv > err.txt 2>&1 && exit 1
grep -q 'super can only be used in a derived class' err.txt
grep -q 'this can only be used in a class' err.txt
if grep -q Fatal err.txt; then exit 1; fi
echo PASSED
