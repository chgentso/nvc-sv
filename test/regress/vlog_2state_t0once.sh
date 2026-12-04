set -xe

# An always @(...) block runs once at time zero with --2state=all although
# its input has an event then, in every engine (vlog_2state_t0once.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

for m in off all; do
  for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
           "auto:--sv-engine=auto" "kern:--rtl-islands=off"; do
    w=${e%%:*}$m
    nvc --work=w$w -a $TESTDIR/regress/vlog_2state_t0once.sv \
        -e ${e#*:} --2state=$m vlog_2state_t0once -r 2>&1 \
      | grep '^t[12]:' > $w.txt
    printf 't1: 1 1 1 1 1\nt2: 2 1 2 2 2\n' | diff -u - $w.txt
  done
done
