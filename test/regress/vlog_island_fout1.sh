set -xe

# Writes through output and inout arguments of function calls in
# combinational processes give the same values with islands, with
# --sv-engine=fast and with --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

for m in off default fast; do
  case $m in
    off) eopt=--rtl-islands=off ;;
    default) eopt= ;;
    fast) eopt=--sv-engine=fast ;;
  esac
  nvc --work=w$m -a $TESTDIR/regress/vlog_island_fout1.sv \
      -e $eopt vlog_island_fout1 -r > $m.txt 2>&1
  cat $m.txt
  grep -q '^2 v=6 w=1 r=8$' $m.txt
  grep -q '^3 v=-8 w=2 r=1$' $m.txt
  ! grep -q FAILED $m.txt
done
