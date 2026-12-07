set -xe

# The time-zero event of a net seen only through hierarchical references,
# in every engine and mode, elaborated and run together or separately
# (vlog_2state_href1.sv); one --2state mode per test (href1: off,
# href1b: islands, href1c: all) so that each stays well inside the
# time limit of a slow sanitizer build

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

for m in islands; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_href1.sv \
        -e ${e#*:} --2state=$m vlog_2state_href1 -r 2>&1 \
      | grep '^c1=' > $w.txt
    echo 'c1=1 c2=1' | diff -u - $w.txt
    nvc --work=w$w -e ${e#*:} --2state=$m vlog_2state_href1
    nvc --work=w$w -r vlog_2state_href1 2>&1 | grep '^c1=' > $w-sep.txt
    echo 'c1=1 c2=1' | diff -u - $w-sep.txt
  done
done
