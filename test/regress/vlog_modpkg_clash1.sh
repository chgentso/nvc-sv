set -e

# A module and a package with the same name cannot be in one library

cat > t.sv <<'EOS'
module bar;
endmodule
package bar;
  function int next(); return 1; endfunction
endpackage
module t;
  bar u_bar ();
endmodule
EOS

nvc -a t.sv
nvc -e t > err.txt 2>&1 && exit 1
grep "cannot instantiate 'bar' as library unit WORK.BAR is not a module" err.txt
grep "a module and a package with the same name" err.txt
nvc -e bar > err.txt 2>&1 && exit 1
grep "package 'bar' cannot be elaborated as a top-level unit" err.txt
echo PASSED
