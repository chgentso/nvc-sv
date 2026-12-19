set -xe

# Separate -e and -r persistence: package functions/tasks, package-scoped
# classes (instance, static, constructor, nested, forked, virtual),
# parameterised class specialisations, $unit subroutines/classes, and
# module-scoped classes.
nvc -a $TESTDIR/regress/vlog_cover_pkgcls.sv \
    -e --cover=statement,branch vlog_cover_pkgcls
[ -f vlog_cover_pkgcls.ncdb ]
nvc -r vlog_cover_pkgcls | tee run.out
grep -q 'PASSED' run.out

nvc --cover-export --format=xml --relative=$TESTDIR/regress -o once.xml \
    vlog_cover_pkgcls.ncdb

# Package scopes present with no duplicate top-level COV_PKG scope tags
grep -q '<scope name="COV_PKG" block_name="COV_PKG"' once.xml
[ "$(grep -c '<scope name="COV_PKG" ' once.xml)" -eq 1 ]
grep -q '<scope name="pkg_fn"' once.xml
grep -q '<scope name="pkg_case_fn"' once.xml
grep -q '<scope name="pkg_tern_fn"' once.xml
grep -q '<scope name="pkg_tsk"' once.xml
grep -q '<scope name="PkgCls"' once.xml
grep -q '<scope name="new"' once.xml
grep -q '<scope name="vf"' once.xml
grep -q '<scope name="helper"' once.xml
grep -q '<scope name="forked_bump"' once.xml
grep -q '<scope name="Inner"' once.xml
grep -q '<scope name="scale"' once.xml
grep -q '<scope name="unit_fn"' once.xml
grep -q '<scope name="UnitCls"' once.xml
grep -q '<scope name="\$spec\$sub_mod\$ModCls"' once.xml

# Compiler-synthesised %p helper methods are not emitted as coverage scopes
if grep -qE '__cname|__oidn|__cl"|__pn|__ps0|__ps1|__p0|__p1' once.xml; then
  echo "unexpected synthetic method in coverage XML" >&2
  exit 1
fi

# Visited and unvisited bins in pkg_fn (x=3 => true hit, false miss)
grep -q 'pkg_fn\..*BIN_TRUE" data="1"' once.xml
grep -q 'pkg_fn\..*BIN_FALSE" data="0"' once.xml

# Visited and unvisited bins in pkg_case_fn (sel=0 hit, sel=1 & default miss)
grep -q 'pkg_case_fn\..*_B0\.BIN_CHOICE" data="1"' once.xml
grep -q 'pkg_case_fn\..*_B1\.BIN_CHOICE" data="0"' once.xml
grep -q 'pkg_case_fn\..*_B_OTHERS\.BIN_CHOICE" data="0"' once.xml

# Visited and unvisited bins in pkg_tern_fn (flag=1 => true hit, false miss)
grep -q 'pkg_tern_fn\..*BIN_TRUE" data="1"' once.xml
grep -q 'pkg_tern_fn\..*BIN_FALSE" data="0"' once.xml

# Visited and unvisited bins in pkg_tsk (take=1 => true hit, false miss)
grep -q 'pkg_tsk\..*BIN_TRUE" data="1"' once.xml
grep -q 'pkg_tsk\..*BIN_FALSE" data="0"' once.xml

# Package-scoped class methods (constructor, vf, static helper, forked, inner)
grep -q 'PkgCls\.new\..*BIN_TRUE" data="1"' once.xml
grep -q 'PkgCls\.new\..*BIN_FALSE" data="0"' once.xml
grep -q 'PkgCls\.vf\..*BIN_TRUE" data="0"' once.xml
grep -q 'PkgCls\.vf\..*BIN_FALSE" data="1"' once.xml
grep -q 'PkgCls\.helper\..*BIN_TRUE" data="0"' once.xml
grep -q 'PkgCls\.helper\..*BIN_FALSE" data="1"' once.xml
grep -q 'PkgCls\.forked_bump\._S0._S0" data="1"' once.xml
grep -q 'PkgCls\.forked_bump\..*BIN_TRUE" data="1"' once.xml
grep -q 'PkgCls\.forked_bump\..*BIN_FALSE" data="0"' once.xml
grep -q 'PkgCls\.Inner\.scale\..*BIN_TRUE" data="0"' once.xml
grep -q 'PkgCls\.Inner\.scale\..*BIN_FALSE" data="1"' once.xml

# $unit function and class
grep -q 'unit_fn\..*BIN_TRUE" data="1"' once.xml
grep -q 'unit_fn\..*BIN_FALSE" data="0"' once.xml
grep -q 'UnitCls\.add_one\..*BIN_TRUE" data="1"' once.xml
grep -q 'UnitCls\.add_one\..*BIN_FALSE" data="0"' once.xml

# Module-scoped class (u1 takes true, u2 takes false)
grep -q 'ModCls\.pick\..*BIN_TRUE" data="1"' once.xml
grep -q 'ModCls\.pick\..*BIN_FALSE" data="1"' once.xml

# Parameterised class specialisations hit independently
grep -q 'Box@84\$8\.clamp\..*BIN_TRUE" data="1"' once.xml
grep -q 'Box@84\$8\.clamp\..*BIN_FALSE" data="0"' once.xml
grep -q 'Box@84\$16\.clamp\..*BIN_TRUE" data="0"' once.xml
grep -q 'Box@84\$16\.clamp\..*BIN_FALSE" data="1"' once.xml

# Re-running accumulates counts cleanly
nvc -r vlog_cover_pkgcls | tee run2.out
grep -q 'PASSED' run2.out
nvc --cover-export --format=xml --relative=$TESTDIR/regress -o twice.xml \
    vlog_cover_pkgcls.ncdb
grep -q 'pkg_fn\..*BIN_TRUE" data="2"' twice.xml
grep -q 'pkg_fn\..*BIN_FALSE" data="0"' twice.xml
grep -q 'ModCls\.pick\..*BIN_TRUE" data="2"' twice.xml
grep -q 'ModCls\.pick\..*BIN_FALSE" data="2"' twice.xml

# HTML report exports cleanly and contains package/class source info
nvc --cover-report -o html_rpt vlog_cover_pkgcls.ncdb
[ -f html_rpt/index.html ]
grep -q 'COV_PKG' html_rpt/index.html
grep -q 'vlog_cover_pkgcls.sv' html_rpt/hier/*.html

# All 4 SV engines produce identical coverage XML
for eng in auto islands fast core; do
  rm -rf work eng.ncdb eng.xml
  nvc -a $TESTDIR/regress/vlog_cover_pkgcls.sv \
      -e --cover=statement,branch --sv-engine=$eng \
      --cover-file=eng.ncdb vlog_cover_pkgcls \
      -r | grep -q 'PASSED'
  nvc --cover-export --format=xml --relative=$TESTDIR/regress -o eng.xml \
      eng.ncdb
  diff -u once.xml eng.xml
done

# Protected (IEEE 1735) package/class respects cover_should_emit_scope()
if command -v mk_1735 >/dev/null 2>&1 && mk_1735 keygen prot_key.pem 2048; then
  rm -rf work prot.ncdb prot.xml
  cat > prot_pkg.sv <<'EOF'
package secret_cov_pkg;
  function automatic int secret_fn(input bit b);
    if (b)
      return 11;
    else
      return 22;
  endfunction
  class SecretCls;
    function automatic int secret_m(input bit b);
      if (b)
        return 33;
      else
        return 44;
    endfunction
  endclass
endpackage
EOF
  mk_1735 encrypt --key prot_key.pem --lang sv --in prot_pkg.sv --out prot_pkg.svp
  rm -f prot_pkg.sv
  cat > prot_tb.sv <<'EOF'
module prot_tb;
  initial begin
    automatic secret_cov_pkg::SecretCls c = new();
    if (secret_cov_pkg::secret_fn(1'b1) != 11) $fatal(1, "secret_fn");
    if (c.secret_m(1'b0) != 44) $fatal(1, "secret_m");
    $display("PASSED");
  end
endmodule
EOF
  nvc --protect-key=prot_key.pem -a prot_pkg.svp prot_tb.sv \
      -e --cover=statement,branch --cover-file=prot.ncdb prot_tb -r \
      | grep -q 'PASSED'
  nvc --cover-export --format=xml --relative=. -o prot.xml prot.ncdb
  if grep -qE 'secret_fn|SecretCls|secret_m' prot.xml; then
    echo "protected package/class leaked into coverage XML" >&2
    exit 1
  fi
fi
