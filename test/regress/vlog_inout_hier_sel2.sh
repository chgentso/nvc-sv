set -xe

# An inout port connected to a select of a hierarchical net sees the
# other drivers of the net when the design is elaborated and run by
# separate commands, as when one command does both

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

for top in vlog_inout_hier_sel vlog_inout_hier_sel2; do
  for m in off default fast; do
    case $m in
      off) eopt=--rtl-islands=off ;;
      default) eopt= ;;
      fast) eopt=--sv-engine=fast ;;
    esac
    nvc --work=w$m$top -a $TESTDIR/regress/$top.sv -e $eopt $top
    nvc --work=w$m$top -r $top > $m$top.txt 2>&1
    cat $m$top.txt
    grep -q '^PASSED$' $m$top.txt
    nvc --work=x$m$top -a $TESTDIR/regress/$top.sv -e $eopt $top -r \
        > x$m$top.txt 2>&1
    grep -q '^PASSED$' x$m$top.txt
  done
done
