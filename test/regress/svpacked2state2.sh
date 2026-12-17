set -xe

# A two-state packed structure member in every engine

for eng in "--rtl-islands=off" "--sv-engine=islands" "--sv-engine=fast" "--sv-engine=core" "--sv-engine=auto"; do
  nvc-sv -a $TESTDIR/regress/svpacked2state2.sv -e $eng svpacked2state2 -r 2>&1 | tee out
  grep -q "^o=11000000000000000000000111 rd=000000000000000000000$" out
  grep -q "^o=11000000000000000000010111 rd=000000000000000000000$" out
done
