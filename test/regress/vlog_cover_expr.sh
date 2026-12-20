set -xe

# Separate -e and -r persistence with --cover=expression
nvc -a $TESTDIR/regress/vlog_cover_expr.sv \
    -e --cover=expression vlog_cover_expr
[ -f vlog_cover_expr.ncdb ]
nvc -r vlog_cover_expr | tee run.out
grep -q 'PASSED' run.out

nvc --cover-export --format=xml --relative=$TESTDIR/regress -o once.xml \
    vlog_cover_expr.ncdb

# Expression bins present in module, submodule, continuous assign, net decl,
# always_comb, always_ff, function, task, package, and class
grep -q '<expression hier=' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P0\._E0\.BIN_0_1' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P0\._E0\.BIN_1_0' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P0\._E0\.BIN_1_1' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P1\._E0\.BIN_0_0' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P1\._E0\.BIN_0_1' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P1\._E0\.BIN_1_0' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P2\._E0\.BIN_0_0' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P2\._E0\.BIN_1_1' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P3\._E0\.BIN_0_0' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P3\._E0\.BIN_1_1' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P4\._E0\.BIN_0_1' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P5\._E0\.BIN_0_0' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P6\._E0\.BIN_FALSE' once.xml
grep -q 'WORK\.vlog_cover_expr\.u0\._P6\._E0\.BIN_TRUE' once.xml

# Verified hit/miss counts on u0:
# Stimulus for (a,b) hits (0,0), (1,0), (1,1); never (0,1)!
grep -qE 'u0\._P0\._E0\.BIN_0_1" data="0"' once.xml
grep -qE 'u0\._P0\._E0\.BIN_1_0" data="[1-9]' once.xml
grep -qE 'u0\._P0\._E0\.BIN_1_1" data="[1-9]' once.xml
grep -qE 'u0\._P1\._E0\.BIN_0_0" data="[1-9]' once.xml
grep -qE 'u0\._P1\._E0\.BIN_0_1" data="0"' once.xml
grep -qE 'u0\._P1\._E0\.BIN_1_0" data="[1-9]' once.xml
grep -qE 'u0\._P2\._E0\.BIN_0_1" data="0"' once.xml
grep -qE 'u0\._P2\._E0\.BIN_0_0" data="[1-9]' once.xml
grep -qE 'u0\._P6\._E0\.BIN_FALSE" data="[1-9]' once.xml
grep -qE 'u0\._P6\._E0\.BIN_TRUE" data="[1-9]' once.xml

# Multi-bit bitwise masking (u0._P8: bus & 8'h0f) must NOT emit expression bins
if grep -q 'u0\._P8\.' once.xml; then
  echo "unexpected expression bin for multi-bit bitwise &" >&2
  exit 1
fi

# // coverage off pragma excludes y_off (u0._Dy_off)
if grep -q 'u0\._Dy_off' once.xml; then
  echo "coverage-off wire leaked into coverage XML" >&2
  exit 1
fi

# Package and class expression coverage
grep -q '<scope name="EXPR_PKG" block_name="EXPR_PKG"' once.xml
grep -qE 'EXPR_PKG\.pkg_and_fn\..*BIN_1_1" data="1"' once.xml
grep -qE 'EXPR_PKG\.pkg_and_fn\..*BIN_0_1" data="0"' once.xml
grep -qE 'EXPR_PKG\.pkg_and_fn\..*BIN_1_0" data="0"' once.xml
grep -qE 'EXPR_PKG\.ExprCls\.cls_or_fn\..*BIN_0_0" data="1"' once.xml
grep -qE 'EXPR_PKG\.ExprCls\.cls_or_fn\..*BIN_0_1" data="0"' once.xml
grep -qE 'EXPR_PKG\.ExprCls\.cls_or_fn\..*BIN_1_0" data="0"' once.xml

# Function/task relational expressions
grep -qE 'fn_eq\..*BIN_TRUE" data="1"' once.xml
grep -qE 'fn_eq\..*BIN_FALSE" data="1"' once.xml
grep -qE 'tsk_rel\..*BIN_TRUE" data="1"' once.xml

# Re-running accumulates counts cleanly
nvc -r vlog_cover_expr | tee run2.out
grep -q 'PASSED' run2.out
nvc --cover-export --format=xml --relative=$TESTDIR/regress -o twice.xml \
    vlog_cover_expr.ncdb
grep -qE 'EXPR_PKG\.pkg_and_fn\..*BIN_1_1" data="2"' twice.xml
grep -qE 'EXPR_PKG\.ExprCls\.cls_or_fn\..*BIN_0_0" data="2"' twice.xml

# --cover-merge preserves expression coverage
nvc --cover-merge -o merged.ncdb vlog_cover_expr.ncdb vlog_cover_expr.ncdb
nvc --cover-export --format=xml --relative=$TESTDIR/regress -o merged.xml \
    merged.ncdb
grep -qE 'EXPR_PKG\.pkg_and_fn\..*BIN_1_1" data="4"' merged.xml

# HTML report and Cobertura XML export succeed
nvc --cover-report -o html_rpt vlog_cover_expr.ncdb
[ -f html_rpt/index.html ]
grep -qi 'Expression' html_rpt/index.html
nvc --cover-export --format=cobertura --relative=$TESTDIR/regress \
    -o cob.xml vlog_cover_expr.ncdb
grep -q '<coverage' cob.xml

# --cover=all includes expression coverage
rm -rf work all.ncdb all.xml
nvc -a $TESTDIR/regress/vlog_cover_expr.sv \
    -e --cover=all --cover-file=all.ncdb vlog_cover_expr -r | grep -q 'PASSED'
nvc --cover-export --format=xml --relative=$TESTDIR/regress -o all.xml all.ncdb
grep -q '<expression hier=' all.xml

# Without --cover=expression, zero expression items are emitted
rm -rf work noexpr.ncdb noexpr.xml
nvc -a $TESTDIR/regress/vlog_cover_expr.sv \
    -e --cover=statement,branch --cover-file=noexpr.ncdb vlog_cover_expr \
    -r | grep -q 'PASSED'
nvc --cover-export --format=xml --relative=$TESTDIR/regress \
    -o noexpr.xml noexpr.ncdb
if grep -q '<expression ' noexpr.xml; then
  echo "unexpected expression item when --cover=expression is off" >&2
  exit 1
fi

# Exact XML count parity across all SV engines
for eng in auto islands fast core; do
  rm -rf work eng.ncdb eng.xml
  nvc -a $TESTDIR/regress/vlog_cover_expr.sv \
      -e --cover=expression --sv-engine=$eng \
      --cover-file=eng.ncdb vlog_cover_expr \
      -r | grep -q 'PASSED'
  nvc --cover-export --format=xml --relative=$TESTDIR/regress -o eng.xml \
      eng.ncdb
  diff -u once.xml eng.xml
done

# Protected (IEEE 1735) package/module respects cover_should_emit_scope()
if command -v mk_1735 >/dev/null 2>&1 && mk_1735 keygen prot_key.pem 2048; then
  rm -rf work prot.ncdb prot.xml
  cat > prot_expr.sv <<'EOF'
package secret_expr_pkg;
  function automatic logic secret_and(input logic a, input logic b);
    return a && b;
  endfunction
endpackage
EOF
  mk_1735 encrypt --key prot_key.pem --lang sv --in prot_expr.sv --out prot_expr.svp
  rm -f prot_expr.sv
  cat > prot_expr_tb.sv <<'EOF'
module prot_expr_tb;
  initial begin
    if (!secret_expr_pkg::secret_and(1'b1, 1'b1)) $fatal(1, "secret_and");
    $display("PASSED");
  end
endmodule
EOF
  nvc --protect-key=prot_key.pem -a prot_expr.svp prot_expr_tb.sv \
      -e --cover=expression --cover-file=prot.ncdb prot_expr_tb -r \
      | grep -q 'PASSED'
  nvc --cover-export --format=xml --relative=. -o prot.xml prot.ncdb
  if grep -qE 'SECRET_EXPR_PKG|secret_expr_pkg|secret_and' prot.xml; then
    echo "protected package leaked into expression coverage XML" >&2
    exit 1
  fi
fi
