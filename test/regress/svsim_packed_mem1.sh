set -xe

# Unpacked memories in PackedMem buffers across widths 1..72 in 4-state
# logic and 2-state bit: identical results across --rtl-islands=off,
# --sv-engine=islands, --sv-engine=fast, and --2state=all.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_SVSIM_STATS
export NVC_SVSIM_STRICT=1

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

run_case() {
  local w=$1; shift
  nvc --work=$w -a $TESTDIR/regress/svsim_packed_mem1.sv \
      -e "$@" svsim_packed_mem1 -r 2>&1 | nodebug > $w.txt
}

run_case off --rtl-islands=off
run_case isl --sv-engine=islands
NVC_SVSIM_STATS=1 nvc --work=fast -a $TESTDIR/regress/svsim_packed_mem1.sv \
    -e --sv-engine=fast svsim_packed_mem1 -r > fast.raw 2>&1
nodebug < fast.raw > fast.txt

diff -u off.txt isl.txt
diff -u off.txt fast.txt

grep -q '^SVSIM: FAST.PM_ROM_COMB#0 svsim' fast.raw
grep -q '^SVSIM: FAST.PM_PORT_CHILD#0 svsim' fast.raw
grep -q '^SVSIM: FAST.PM_PORT_WRAP#0 svsim' fast.raw
grep -q '^SVSIM: FAST.PM_RAM4#.* svsim' fast.raw
grep -q '^SVSIM: FAST.PM_RAM2#.* svsim' fast.raw

# --2state and --2state=all agreement across engines, no B planes in svsim
run_case isl_2s --2state --sv-engine=islands
run_case fast_2s --2state --sv-engine=fast
diff -u isl_2s.txt fast_2s.txt

run_case off2 --2state=all --rtl-islands=off
run_case isl2 --2state=all --sv-engine=islands
NVC_SVSIM_RTSTATS=1 nvc --work=fast2 -a $TESTDIR/regress/svsim_packed_mem1.sv \
    -e --2state=all --sv-engine=fast svsim_packed_mem1 -r > fast2.raw 2>&1
nodebug < fast2.raw > fast2.txt

diff -u off2.txt isl2.txt
diff -u off2.txt fast2.txt
grep -q '^SVSIM-RT: .* planes=2 ' fast2.raw
