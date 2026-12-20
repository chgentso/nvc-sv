set -e

cat > s4.hex <<'EOF'
1111_0001
2222_0002
3333_0003
4444_0004
EOF

cat > s4.bin <<'EOF'
0000_0000_1010_0101
1111_0000_0101_1010
0101_0101_1100_0011
EOF

nvc -a $TESTDIR/regress/vlog_sparse4.sv

# Dense run
NVC_SPARSE_THRESHOLD=0 nvc -e vlog_sparse4 -r vlog_sparse4 2>&1 \
  | grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' > dense.out
cp s4_out.hex dense_dump.hex

# Forced-sparse run
NVC_SPARSE_THRESHOLD=1 nvc -e vlog_sparse4 -r --stats vlog_sparse4 > sparse_raw.out 2>&1
grep -q "sparse:3/" sparse_raw.out
grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' sparse_raw.out > sparse.out
cp s4_out.hex sparse_dump.hex

diff -u dense.out sparse.out
diff -u dense_dump.hex sparse_dump.hex

echo "PASSED4"
