set -xe

# Oscillating combinational loops in svsim bodies stop at the delta cycle
# limit at the same time as with --rtl-islands=off (the hints may name
# other processes of the loop)

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc --work=woff -a $TESTDIR/regress/svsim_comb3.sv \
    -e --rtl-islands=off svsim_comb3
NVC_SVSIM_STATS=1 nvc --work=wf -a $TESTDIR/regress/svsim_comb3.sv \
    -e --sv-engine=fast svsim_comb3 > elab.txt
grep -q '^SVSIM: WF.L_PROC#0 svsim (' elab.txt
grep -q '^SVSIM: WF.L_HALF#0 svsim (' elab.txt

for p in proc assign; do
  ! nvc --work=woff -r svsim_comb3 +$p > off_$p.txt 2>&1
  ! nvc --work=wf -r svsim_comb3 +$p > f_$p.txt 2>&1
  grep -q '^\*\* Fatal: 5ns+10000: limit of 10000 delta cycles reached' \
       off_$p.txt
  (grep '^\*\* Fatal' off_$p.txt) > ps1.tmp || true
  (grep '^\*\* Fatal' f_$p.txt) > ps2.tmp || true
  diff ps1.tmp ps2.tmp
  ! grep -q 'not reached' f_$p.txt
done
