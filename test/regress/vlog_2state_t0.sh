set -xe

# The time-0 run of level-sensitive always blocks is the default with
# --2state in the kernel, the RTL islands and the SV engine;
# --no-2state-time0 restores the old behaviour; --2state-time0 without
# --2state is an error, --no-2state-time0 is accepted

# The engines are split over vlog_2state_t0 (kernel, separate runs and
# errors), vlog_2state_t0isl and vlog_2state_t0sv so that each stays well
# inside the time limit of a slow sanitizer build

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

run() {
  _w=$1; shift
  nvc --work=w$_w "$@" 2>&1 \
    | grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^SVSIM' \
         -e '^   Initial procedure' || true
}

for e in "k:--rtl-islands=off"
do
  w=${e%%:*}
  run $w --2state=all -a $TESTDIR/regress/vlog_2state_t0.sv \
      -e ${e#*:} vlog_2state_t0 -r > on$w.txt
  printf '5 6 7 0 0\n5\n' | diff -u - on$w.txt
  # the flag is still accepted
  run x$w --2state=all --2state-time0 -a $TESTDIR/regress/vlog_2state_t0.sv \
      -e ${e#*:} vlog_2state_t0 -r > x$w.txt
  diff -u on$w.txt x$w.txt
  NVC_2STATE=all run e$w -a \
      $TESTDIR/regress/vlog_2state_t0.sv -e ${e#*:} vlog_2state_t0 \
      -r > env$w.txt
  diff -u on$w.txt env$w.txt
  run off$w --2state=all --no-2state-time0 -a \
      $TESTDIR/regress/vlog_2state_t0.sv -e ${e#*:} vlog_2state_t0 -r \
      > off$w.txt
  printf '0 0 7 0 0\n5\n' | diff -u - off$w.txt
  NVC_2STATE=all NVC_2STATE_TIME0=0 run eoff$w -a \
      $TESTDIR/regress/vlog_2state_t0.sv -e ${e#*:} vlog_2state_t0 -r \
      > eoff$w.txt
  diff -u off$w.txt eoff$w.txt
  # four-state is unchanged by the default and by the options
  run 4$w -a $TESTDIR/regress/vlog_2state_t0.sv -e ${e#*:} vlog_2state_t0 \
      -r > 4$w.txt
  run 4n$w --no-2state-time0 -a $TESTDIR/regress/vlog_2state_t0.sv \
      -e ${e#*:} vlog_2state_t0 -r > 4n$w.txt
  diff -u 4$w.txt 4n$w.txt
done

# Elaborated with the default, run separately; opt-out at run time
nvc --work=wsep --2state=all -a $TESTDIR/regress/vlog_2state_t0.sv \
    -e --rtl-islands=off vlog_2state_t0
run sep -r vlog_2state_t0 > sep.txt
diff -u onk.txt sep.txt
run sep -r --no-2state-time0 vlog_2state_t0 > sepoff.txt
diff -u offk.txt sepoff.txt
# Elaborated with the opt-out
nvc --work=wsepo --2state=all -a $TESTDIR/regress/vlog_2state_t0.sv \
    -e --no-2state-time0 --rtl-islands=off vlog_2state_t0
run sepo -r vlog_2state_t0 > sepo.txt
diff -u offk.txt sepo.txt

# Four-state: an error
nvc --work=w4 -a $TESTDIR/regress/vlog_2state_t0.sv
nvc --work=w4 -e --no-2state-time0 vlog_2state_t0
if nvc --work=w4 -e --2state-time0 vlog_2state_t0 > err.txt 2>&1; then
  exit 1
fi
grep -q 'requires --2state' err.txt
