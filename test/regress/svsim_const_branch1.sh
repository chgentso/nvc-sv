set -xe

# Constant V_IF and V_CASE branches on parameters inside always blocks fold
# away dead $display/$finish branches, allowing svsim absorption with zero
# syscall ejection while matching --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_const_branch1.sv \
    -e --rtl-islands=off svsim_const_branch1 -r 2>&1 | nodebug > off.txt
nvc --work=wdef -a $TESTDIR/regress/svsim_const_branch1.sv \
    -e svsim_const_branch1 -r 2>&1 | nodebug > def.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_const_branch1.sv \
    -e --sv-engine=fast svsim_const_branch1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u off.txt def.txt
diff -u off.txt f.txt

# Both parameterised instances absorb all 3 always blocks with zero syscall ejection
test "$(grep -c '^SVSIM-DESC: WF\.CONST_BRANCH_CELL' f.raw)" -eq 2
! grep '^SVSIM-DESC: WF\.CONST_BRANCH_CELL' f.raw | grep -q 'syscall'
! grep '^SVSIM-DESC: WF\.CONST_BRANCH_CELL' f.raw | grep -q 'ejected:'
