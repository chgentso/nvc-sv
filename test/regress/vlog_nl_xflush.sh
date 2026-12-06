set -xe

# The fast engine gives the output of the default engine and of the run
# with the islands off when unknown values send table cells to the general
# evaluation

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=wd -a $TESTDIR/regress/vlog_nl_xflush.sv -e vlog_nl_xflush nl_gsr
nvc --work=wf -a $TESTDIR/regress/vlog_nl_xflush.sv \
    -e --sv-engine=fast vlog_nl_xflush nl_gsr
nvc --work=wo -a $TESTDIR/regress/vlog_nl_xflush.sv \
    -e --rtl-islands=off vlog_nl_xflush nl_gsr

nvc --work=wd -r vlog_nl_xflush 2>&1 | grep -E '^[0-9]+: ' > d.txt
nvc --work=wf -r vlog_nl_xflush 2>&1 | grep -E '^[0-9]+: ' > f.txt
nvc --work=wo -r vlog_nl_xflush 2>&1 | grep -E '^[0-9]+: ' > o.txt
diff -u o.txt d.txt
diff -u o.txt f.txt
test "$(wc -l < o.txt)" = 40
grep -q 'a=x' o.txt
