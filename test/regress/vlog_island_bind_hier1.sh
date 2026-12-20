set -xe

# Oversized generate loop with multi-driver packed vectors, gen-local signals,
# and a read-only bind observer must not split generate templates across
# islands (no IPROC_EJ_TOO_LARGE cascade) and must match --rtl-islands=off.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

for m in off default fast wave; do
  case $m in
    off) eopt=--rtl-islands=off ropt= ;;
    default) eopt= ropt= ;;
    fast) eopt=--sv-engine=fast ropt= ;;
    wave) eopt= ropt=--wave=w.fst ;;
  esac
  nvc --work=w$m -a $TESTDIR/regress/vlog_island_bind_hier1.sv \
      -e $eopt vlog_island_bind_hier1 -r $ropt > $m.txt 2>&1
  grep -q '^PASS$' $m.txt
  grep -E '^t=' $m.txt > $m.lines
done

diff -u off.lines default.lines
diff -u off.lines fast.lines
diff -u off.lines wave.lines
test -s w.fst

# Verify the oversized DUT stayed partitioned into islands (not ejected back
# to a single tiny island of res_o/any_o assigns).
NVC_ISLAND_STATS=1 nvc --work=wdefault -r vlog_island_bind_hier1 > stats.txt 2>&1
grep -q 'ISLAND_STATS: [2-9] islands' stats.txt
