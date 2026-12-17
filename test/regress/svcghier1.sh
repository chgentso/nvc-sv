set -xe

# A covergroup with hierarchical coverpoints constructed at its declaration,
# in every engine

for eng in "--sv-engine=islands" "--sv-engine=fast" "--sv-engine=core" "--sv-engine=auto"; do
  nvc-sv -a $TESTDIR/regress/svcghier1.sv -e $eng svcghier1 -r 2>&1 | tee out
  grep -q "^cov 66.67" out
  grep -q "^cp 66.67" out
  if grep -qi "fatal" out; then exit 1; fi
done
