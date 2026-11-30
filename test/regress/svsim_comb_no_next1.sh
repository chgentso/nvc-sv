set -xe

# Combinational-only scalar nets omit A'/B' next-value planes: identical
# results across --rtl-islands=off, --sv-engine=islands, --sv-engine=fast,
# NVC_SVSIM_2S=1, and --2state=all.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_SVSIM_STATS
unset NVC_SVSIM_2S NVC_SVSIM_RTSTATS
export NVC_SVSIM_STRICT=1

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
     -e '^SVSIM' || true
}

run_case() {
  local w=$1; shift
  nvc --work=$w -a $TESTDIR/regress/svsim_comb_no_next1.sv \
      -e "$@" svsim_comb_no_next1 -r 2>&1 | nodebug > $w.txt
}

run_case off --rtl-islands=off
run_case isl --sv-engine=islands

NVC_SVSIM_STATS=1 NVC_SVSIM_RTSTATS=1 nvc --work=fast \
    -a $TESTDIR/regress/svsim_comb_no_next1.sv \
    -e --sv-engine=fast svsim_comb_no_next1 -r > fast.raw 2>&1
nodebug < fast.raw > fast.txt

diff -u off.txt isl.txt
diff -u off.txt fast.txt

grep -q '^SVSIM: FAST.CNN_PURE_COMB#0 svsim' fast.raw
grep -q '^SVSIM: FAST.CNN_CHILD#0 svsim' fast.raw
grep -q '^SVSIM: FAST.CNN_PARENT#0 svsim' fast.raw
grep -q '^SVSIM-RT: .* planes=4 ff_words=' fast.raw

# 2-state cone variants (NVC_SVSIM_2S=1)
NVC_SVSIM_2S=1 nvc --work=fast2s -a $TESTDIR/regress/svsim_comb_no_next1.sv \
    -e --sv-engine=fast svsim_comb_no_next1 -r 2>&1 | nodebug > fast2s.txt
diff -u off.txt fast2s.txt

# --2state=all across all engines (no B/B' planes in svsim)
run_case off2 --2state=all --rtl-islands=off
run_case isl2 --2state=all --sv-engine=islands
NVC_SVSIM_RTSTATS=1 nvc --work=fast2 -a $TESTDIR/regress/svsim_comb_no_next1.sv \
    -e --2state=all --sv-engine=fast svsim_comb_no_next1 -r > fast2.raw 2>&1
nodebug < fast2.raw > fast2.txt

diff -u off2.txt isl2.txt
diff -u off2.txt fast2.txt
grep -q '^SVSIM-RT: .* planes=2 ff_words=' fast2.raw
