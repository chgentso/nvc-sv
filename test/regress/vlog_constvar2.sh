set -xe

# A variable with a constant initial value that the design never writes
# (vlog_constvar2.sv) is read as that constant.  A tool can read it; a
# write by a path the access plan cannot see is refused under the default
# --access=auto, never ignored, and works when --access makes it writable

unset NVC_ACCESS NVC_SV_ENGINE NVC_RTL_ISLANDS

out() {
  grep -v -e '^\*\* Debug:' -e '\$finish called' -e '^SVSIM' -e '^   ' || true
}

nvc -a $TESTDIR/regress/vlog_constvar2.sv -e vlog_constvar2
nvc -r vlog_constvar2 2>&1 | out > auto.txt
grep -q '^read cfg: ok=1 value=05 q=15' auto.txt
grep -q '^deposit cfg: ok=0' auto.txt
grep -q 'vlog_constvar2.u.cfg cannot be written' auto.txt
grep -q '^after: value=05 q=14' auto.txt

for a in full 'rw:vlog_constvar2.u.cfg'; do
  nvc -r --access=$a vlog_constvar2 2>&1 | out > rw.txt
  grep -q '^deposit cfg: ok=1' rw.txt
  grep -q '^after: value=40 q=51' rw.txt
done
