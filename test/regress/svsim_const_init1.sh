set -xe

# Constant if/else chains on parameters in initial blocks fold away dead
# $display branches, allowing init_block_ok and always @(list) readers of
# init-only constant variables to be absorbed into svsim, while taken
# $display branches still execute.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_const_init1.sv \
    -e --rtl-islands=off svsim_const_init1 -r 2>&1 | nodebug > off.txt
nvc --work=wdef -a $TESTDIR/regress/svsim_const_init1.sv \
    -e svsim_const_init1 -r 2>&1 | nodebug > def.txt
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_const_init1.sv \
    -e --sv-engine=fast svsim_const_init1 -r 2>&1 | nodebug > f.raw

grep -v '^SVSIM' f.raw > f.txt
diff -u off.txt def.txt
diff -u off.txt f.txt

# Taken $display branch must still execute
grep -q '^BAD MODE$' f.txt

# Both valid parameterisations absorb initial + always @(a or b or c) with 0 ejected
test "$(grep -c '^SVSIM-DESC: WF\.CFG_MUX.*assign=1 comb=1 .*' f.raw)" -ge 2
! grep '^SVSIM-DESC: WF\.CFG_MUX' f.raw | grep -v 'ejected:initial=1' | grep -q 'ejected:'
