set -xe

# --2state-time0 in the kernel, the RTL islands and the SV engine; without
# the flag nothing changes; the flag without --2state is an error

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

run() {
  nvc --work=w$1 "${@:2}" 2>&1 \
    | grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^SVSIM' \
         -e '^   Initial procedure' || true
}

for e in "k:--rtl-islands=off" "isl:--sv-engine=islands" "sv:--sv-engine=fast"
do
  w=${e%%:*}
  run $w --2state=all --2state-time0 -a $TESTDIR/regress/vlog_2state_t0.sv \
      -e ${e#*:} vlog_2state_t0 -r > on$w.txt
  printf '5 6 7 0 0\n5\n' | diff -u - on$w.txt
  NVC_2STATE=all NVC_2STATE_TIME0=1 run e$w -a \
      $TESTDIR/regress/vlog_2state_t0.sv -e ${e#*:} vlog_2state_t0 \
      -r > env$w.txt
  diff -u on$w.txt env$w.txt
  run off$w --2state=all -a $TESTDIR/regress/vlog_2state_t0.sv \
      -e ${e#*:} vlog_2state_t0 -r > off$w.txt
  printf '0 0 7 0 0\n5\n' | diff -u - off$w.txt
done

# Elaborated with the flag, run separately
nvc --work=wsep --2state=all -a $TESTDIR/regress/vlog_2state_t0.sv \
    -e --2state-time0 --rtl-islands=off vlog_2state_t0
run sep -r vlog_2state_t0 > sep.txt
diff -u onk.txt sep.txt

# Four-state: an error
nvc --work=w4 -a $TESTDIR/regress/vlog_2state_t0.sv
if nvc --work=w4 -e --2state-time0 vlog_2state_t0 > err.txt 2>&1; then
  exit 1
fi
grep -q 'requires --2state' err.txt
