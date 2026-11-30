set -xe

# A child's output port connected to a net with other drivers is resolved
# with them under islands and --sv-engine=fast as with --rtl-islands=off

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

for m in off default fast; do
  case $m in
    off) eopt=--rtl-islands=off ;;
    default) eopt= ;;
    fast) eopt=--sv-engine=fast ;;
  esac
  nvc --work=w$m -a $TESTDIR/regress/vlog_island_outmd1.sv \
      -e $eopt vlog_island_outmd1 -r > $m.txt 2>&1
  cat $m.txt
  grep -q '^1 a=0 ys=1 ye=x$' $m.txt
  grep -q '^2 a=3 ys=4 ye=x$' $m.txt
  grep -q '^3 a=6 ys=7 ye=x$' $m.txt
done
