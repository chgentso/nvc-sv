set -xe

# A .* connection of unpacked array ports in every engine

for eng in "--sv-engine=islands" "--sv-engine=fast" "--sv-engine=core" "--sv-engine=auto"; do
  nvc-sv -a $TESTDIR/regress/svwildarr1.sv -e $eng svwildarr1 -r 2>&1 | tee out
  grep -q "PASSED" out
  if grep -qi "failed\|fatal" out; then exit 1; fi
done
