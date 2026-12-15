set -xe

# The first change at time zero of a two-state variable is not a timing
# check event (vlog_tcheck_t0init1.v, vlog_tcheck_t0init2.sv): also with
# --2state, in every engine, and when the run reads the elaborated design
# from the library.  vlog_tcheck_t0init3.sh does the same for
# vlog_tcheck_t0init1.v (split so that each fits the time limit of a test
# in a debug build)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_2STATE NVC_2STATE_TIME0

check() {
  grep -q PASSED $1
  ! grep -q -e FAILED -e '\*\*\* Caught' -e fatal_trace -e '\*\* Fatal' $1
}

for t in vlog_tcheck_t0init2.sv; do
  top=${t%.*}
  for s in all islands; do
    for e in "isl:--sv-engine=islands" "sv:--sv-engine=fast" \
             "off:--rtl-islands=off"; do
      w=w$s${e%%:*}
      # The violations after time zero make the run fail
      nvc --work=$w -a $TESTDIR/regress/$t -e ${e#*:} --2state=$s $top -r \
          > $w.txt 2>&1 || true
      check $w.txt

      nvc --work=s$w -a $TESTDIR/regress/$t -e ${e#*:} --2state=$s $top
      nvc --work=s$w -r $top > s$w.txt 2>&1 || true
      check s$w.txt
    done
  done
done
