set -xe

# 2-state time-0 run (default; --no-2state-time0 opts out): a combinational block over flip-flops held at 0 by a
# reset runs at time zero (vlog_2state_t0c906.sv)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

run() {
  _w=$1; shift
  nvc --work=w$_w "$@" 2>&1 \
    | grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^SVSIM' \
         -e '^   Initial procedure' || true
}

S=$TESTDIR/regress/vlog_2state_t0c906.sv

for e in "k:--rtl-islands=off" "isl:--sv-engine=islands" "sv:--sv-engine=fast"
do
  w=${e%%:*}
  run 4$w -a $S -e ${e#*:} vlog_2state_t0c906 -r > 4$w.txt
  echo 'inv=1 seen=1' | diff -u - 4$w.txt
  for m in islands all; do
    run $m$w --2state=$m -a $S -e ${e#*:} \
        vlog_2state_t0c906 -r > $m$w.txt
    echo 'inv=1 seen=1' | diff -u - $m$w.txt
  done
  run off$w --2state=all --no-2state-time0 -a $S -e ${e#*:} vlog_2state_t0c906 -r > off$w.txt
  echo 'inv=0 seen=0' | diff -u - off$w.txt
done
