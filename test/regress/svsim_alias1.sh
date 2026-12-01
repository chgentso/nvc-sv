set -xe

# V_GATE_ALIAS participants (both alias members and representative roots)
# must not be hidden by vlog_svsim_hide_set under --sv-engine=fast.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS
unset NVC_ACCESS NVC_ELAB_MIR

strip_debug() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^   Initial procedure' \
       -e '^SVSIM' || true
}

src=$TESTDIR/regress/vlog_alias1.sv

nvc --work=woff -a $src -e --rtl-islands=off vlog_alias1 -r > off.raw 2>&1
strip_debug < off.raw > off.txt
grep -q '^PASSED$' off.txt

nvc --work=wf -a $src -e --sv-engine=fast vlog_alias1 -r > fast.raw 2>&1
strip_debug < fast.raw > fast.txt
diff -u off.txt fast.txt

nvc --work=wm -a $src -e --sv-engine=fast vlog_alias1
test -f wm/WM.VLOG_ALIAS1.elab.mir
nvc --work=wm -r --access=auto vlog_alias1 > mir.raw 2>&1
strip_debug < mir.raw > mir.txt
diff -u off.txt mir.txt
