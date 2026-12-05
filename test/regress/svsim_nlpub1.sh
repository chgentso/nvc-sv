set -xe

# Cells whose ports are bits of the vectors of a netlist module run by
# svsim: such a bit is published only when something outside svsim reads
# the vector (the observers of the module, a waiting process, a
# hierarchical name, VPI), so the adder publishes its outputs alone.  The
# output equals that of --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
    || true
}

for t in vlog_nl_adder vlog_nl_counter; do
  nvc --work=woff -a $TESTDIR/regress/$t.v \
      -e --rtl-islands=off $t nl_gsr -r 2>&1 | nodebug > off_$t.txt
  NVC_SVSIM_RTSTATS=1 nvc --work=wf -a $TESTDIR/regress/$t.v \
      -e --sv-engine=fast $t nl_gsr -r 2>&1 | nodebug > f_$t.raw
  grep -v '^SVSIM' f_$t.raw > f_$t.txt
  diff -u $TESTDIR/regress/gold/$t.txt off_$t.txt
  diff -u off_$t.txt f_$t.txt
done

grep -q '^SVSIM-RT: .* pub=15 ' f_vlog_nl_adder.raw
grep -q '^SVSIM-RT: .* pub=9 ' f_vlog_nl_counter.raw
