set -xe

pwd
which nvc

nvc -a $TESTDIR/regress/formalgen1.sv --emit-formal-rtlil=formalgen1.il formalgen1
grep -q '^module \\formalgen1_formal' formalgen1.il
test "$(grep -c '^  wire output .*formal_fail_' formalgen1.il)" = 2
if grep -q '^  wire .*input .* \\i$' formalgen1.il; then
  echo "genvar leaked as a monitor input port"
  exit 1
fi

nvc -a $TESTDIR/regress/formalgen1.sv --emit-formal-sv=formalgen1.sv formalgen1
grep -q '^bind formalgen1 formalgen1_formal u_formal (' formalgen1.sv
if grep -q '\.i(' formalgen1.sv; then
  echo "genvar leaked into the bind file"
  exit 1
fi
