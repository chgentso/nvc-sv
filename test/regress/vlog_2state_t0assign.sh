set -xe

# A variable a continuous assignment drives (also through a port) has an
# event at time zero with --2state=islands as without --2state, in every
# engine, elaborated and run in one command or separately
# (vlog_2state_t0assign.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

for m in off islands; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_t0assign.sv \
        -e ${e#*:} --2state=$m vlog_2state_t0assign -r 2>&1 \
      | grep -e '^t[12]:' -e PASSED > $w.txt
    printf 't1: 1 1 0 0 1 1\nt2: 2 1 0 0 1 1\nPASSED\n' | diff -u - $w.txt

    # Elaborated and run separately
    nvc --work=s$w -a $TESTDIR/regress/vlog_2state_t0assign.sv \
        -e ${e#*:} --2state=$m vlog_2state_t0assign
    nvc --work=s$w -r vlog_2state_t0assign 2>&1 \
      | grep -e '^t[12]:' -e PASSED > s$w.txt
    diff -u $w.txt s$w.txt
  done
done
