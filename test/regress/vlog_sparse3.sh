set -e

cat > init.hex <<'EOF'
dead_beef
1234_5678
aaaa_bbbb
cccc_dddd
EOF

cat > at.hex <<'EOF'
@7fffffc
cafe_0001
cafe_0002
@7ffffff
feed_face
EOF

cat > init.bin <<'EOF'
1010_0101
0101_1010
1111_0000
EOF

nvc -a $TESTDIR/regress/vlog_sparse3.sv
nvc -e vlog_sparse3
nvc -r --stats vlog_sparse3 > run.log 2>&1

# Check stats: 2 arrays, 4 pages (memory: page 0 and last page; bmem: page 0 and page 1)
grep -q "sparse:2/4p/" run.log

grep "^LOADER_DONE$" run.log
echo "--- dump_lo.hex ---"
cat dump_lo.hex
echo "--- dump_hi.hex ---"
cat dump_hi.hex
echo "--- dump_bin.bin ---"
cat dump_bin.bin
