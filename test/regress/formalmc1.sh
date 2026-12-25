set -xe

pwd
which nvc

nvc -a $TESTDIR/regress/formalmc1.sv --emit-formal-rtlil=formalmc1.il formalmc1
grep -q '^module \\formalmc1_formal' formalmc1.il
test "$(grep -c '^  wire output .*formal_fail_' formalmc1.il)" = 4
grep -q '^  cell \$ff ' formalmc1.il
if grep -q '^  cell \$dff ' formalmc1.il; then
  echo "single-clock assertion was not promoted to \$ff in mixed multiclock module"
  exit 1
fi
