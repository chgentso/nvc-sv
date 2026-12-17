set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

nvc -a $TESTDIR/regress/vlog_hrefspec1.sv

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=auto" \
           "--sv-engine=fast" "--sv-engine=core"; do
  nvc -e $eng vlog_hrefspec1 -r 2>&1 | tee out
  grep -q "PASSED" out
  if grep -qi "failure\|fatal\|error" out; then exit 1; fi
done
