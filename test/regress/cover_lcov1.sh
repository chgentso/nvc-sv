set -xe

# 1. VHDL coverage -> LCOV
nvc -a $TESTDIR/regress/cover_lcov1.vhd \
    -e --cover=statement,branch cover_lcov1 -r
nvc --cover-export --format=lcov --relative=$TESTDIR/regress \
    -o vhdl.info cover_lcov1.ncdb
cat vhdl.info

grep -q '^TN:COVER_LCOV1$' vhdl.info
grep -q '^SF:cover_lcov1.vhd$' vhdl.info
grep -q '^DA:' vhdl.info
grep -q '^BRDA:' vhdl.info
grep -q '^end_of_record$' vhdl.info

# Ensure multiple statements on the same line are merged into one DA entry
da_total=$(grep -c '^DA:' vhdl.info)
da_uniq=$(grep '^DA:' vhdl.info | cut -d, -f1 | sort -u | wc -l)
[ "$da_total" -eq "$da_uniq" ]

lf_vhdl=$(sed -n 's/^LF://p' vhdl.info)
lh_vhdl=$(sed -n 's/^LH://p' vhdl.info)
brf_vhdl=$(sed -n 's/^BRF://p' vhdl.info)
brh_vhdl=$(sed -n 's/^BRH://p' vhdl.info)
[ "$lf_vhdl" -gt "$lh_vhdl" ]
[ "$brf_vhdl" -gt "$brh_vhdl" ]

# 2. SystemVerilog coverage -> LCOV
nvc -a $TESTDIR/regress/cover_lcov1.sv \
    -e --cover=statement,branch cover_lcov1_sv -r
nvc --cover-export --format=lcov --relative=$TESTDIR/regress \
    -o sv.info cover_lcov1_sv.ncdb
cat sv.info

grep -q '^TN:cover_lcov1_sv$' sv.info
grep -q '^SF:cover_lcov1.sv$' sv.info
grep -q '^DA:' sv.info
grep -q '^BRDA:' sv.info
grep -q '^end_of_record$' sv.info

sv_da_total=$(grep -c '^DA:' sv.info)
sv_da_uniq=$(grep '^DA:' sv.info | cut -d, -f1 | sort -u | wc -l)
[ "$sv_da_total" -eq "$sv_da_uniq" ]

lf_sv=$(sed -n 's/^LF://p' sv.info)
lh_sv=$(sed -n 's/^LH://p' sv.info)
brf_sv=$(sed -n 's/^BRF://p' sv.info)
brh_sv=$(sed -n 's/^BRH://p' sv.info)
[ "$lf_sv" -gt "$lh_sv" ]
[ "$brf_sv" -gt "$brh_sv" ]

# 3. Auto-merged multiple .ncdb files (VHDL + SV)
nvc --cover-export --format=lcov --relative=$TESTDIR/regress \
    -o merged.info cover_lcov1.ncdb cover_lcov1_sv.ncdb
cat merged.info

grep -q '^SF:cover_lcov1.vhd$' merged.info
grep -q '^SF:cover_lcov1.sv$' merged.info
[ "$(grep -c '^end_of_record$' merged.info)" -eq 2 ]

# 4. --exclude-file on --cover-export for both LCOV and Cobertura
nvc --cover-export --format=xml -o vhdl.xml cover_lcov1.ncdb
sed -n 's/.*hier="\([^"]*\)" data="0".*/exclude \1/p' vhdl.xml > ef.txt
cat ef.txt
[ -s ef.txt ]

nvc --cover-export --format=lcov --relative=$TESTDIR/regress \
    --exclude-file=ef.txt -o vhdl_excl.info cover_lcov1.ncdb
cat vhdl_excl.info

lf_excl=$(sed -n 's/^LF://p' vhdl_excl.info)
lh_excl=$(sed -n 's/^LH://p' vhdl_excl.info)
brf_excl=$(sed -n 's/^BRF://p' vhdl_excl.info)
brh_excl=$(sed -n 's/^BRH://p' vhdl_excl.info)
[ "$lf_excl" -lt "$lf_vhdl" ]
[ "$lf_excl" -eq "$lh_excl" ]
[ "$brf_excl" -lt "$brf_vhdl" ]
[ "$brf_excl" -eq "$brh_excl" ]

# Cobertura with and without --exclude-file
nvc --cover-export --format=cobertura --relative=$TESTDIR/regress \
    -o vhdl_cob.xml cover_lcov1.ncdb
nvc --cover-export --format=cobertura --relative=$TESTDIR/regress \
    --exclude-file=ef.txt -o vhdl_cob_excl.xml cover_lcov1.ncdb

! grep -q 'line-rate="1.000000"' vhdl_cob.xml
grep -q 'line-rate="1.000000"' vhdl_cob_excl.xml
grep -q 'branch-rate="1.000000"' vhdl_cob_excl.xml
