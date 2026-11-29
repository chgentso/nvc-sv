set -xe

# Part-select assignments and reads of a 1024-bit register file in
# --sv-engine=fast (svsim_wide1.sv): the output equals that of
# --rtl-islands=off and of the default engine

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_2S

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

nvc --work=woff -a $TESTDIR/regress/svsim_wide1.sv \
    -e --rtl-islands=off svsim_wide1 -r 2>&1 | nodebug > off.txt
nvc --work=wf -a $TESTDIR/regress/svsim_wide1.sv \
    -e --sv-engine=fast svsim_wide1 -r 2>&1 | nodebug > f.txt
nvc --work=wd -a $TESTDIR/regress/svsim_wide1.sv \
    -e svsim_wide1 -r 2>&1 | nodebug > d.txt

diff -u $TESTDIR/regress/gold/svsim_wide1.txt off.txt
diff -u off.txt f.txt
diff -u off.txt d.txt
