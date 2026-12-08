set -xe

# Many instances of tiny cells beside one large RTL module are no netlist for
# --sv-engine=auto: the cells hold a small part of the processes.  Without the
# process share (NVC_SV_AUTO_NL_PROC_PCT=0) the instance counts alone make it
# one.  The values equal those of --rtl-islands=off either way.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_SV_AUTO_NL_CELLS NVC_SV_AUTO_NL_PCT NVC_SV_AUTO_NL_PROC_PCT

nodebug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

src=$TESTDIR/regress/svsim_auto_nl4.v

nvc --work=woff -a $src -e --rtl-islands=off svsim_auto_nl4 \
    -r svsim_auto_nl4 > off.raw 2>&1
nodebug < off.raw > off.txt
grep -q 'q=' off.txt

export NVC_SVSIM_STATS=1 NVC_SV_AUTO_NL_CELLS=8 NVC_SV_AUTO_MIN_FF=4

nvc --work=wa -a $src -e --sv-engine=auto svsim_auto_nl4 \
    -r svsim_auto_nl4 > a.raw 2>&1
nodebug < a.raw > a.txt
diff -u off.txt a.txt
grep -q 'SVSIM-AUTO: .*dut .*-> islands' a.raw
! grep -q 'netlist:' a.raw

NVC_SV_AUTO_NL_PROC_PCT=0 nvc --work=wb -a $src -e --sv-engine=auto \
    svsim_auto_nl4 -r svsim_auto_nl4 > b.raw 2>&1
nodebug < b.raw > b.txt
diff -u off.txt b.txt
grep -q 'SVSIM-AUTO: .*-> svsim: netlist: 8 of 10 instances are leaf cells' b.raw
