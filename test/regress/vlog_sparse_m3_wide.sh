set -e

cat > w128.hex <<'EOF'
00112233445566778899aabbccddeeff
ffeeddccbbaa99887766554433221100
EOF

cat > b256.hex <<'EOF'
0123456789abcdeffedcba9876543210112233445566778899aabbccddeeff00
aaaa5555bbbb6666cccc7777dddd8888eeee9999ffff0000123456789abcdef0
EOF

nvc -a $TESTDIR/regress/vlog_sparse_m3_wide.sv
nvc -e vlog_sparse_m3_wide
nvc -r --stats vlog_sparse_m3_wide > run.log 2>&1
cat run.log

grep -q "^PASSED$" run.log
# 4 sparse arrays, 6 pages (w128:2, b256:2, w512:1, st:1)
grep -q "sparse:4/6p/" run.log

cat > w128_exp.hex <<'EOF'
00112233445566778899aabbccddeeff
ffeeddccbbaa99887766554433221100
xxxxxxxxxxxxxxxxxxxxxxxxxxxxxxxx
EOF
diff -u w128_exp.hex w128_out.hex

cat > b256_exp.hex <<'EOF'
0123456789abcdeffedcba9876543210112233445566778899aabbccddeeff00
aaaa5555bbbb6666cccc7777dddd8888eeee9999ffff0000123456789abcdef0
0000000000000000000000000000000000000000000000000000000000000000
EOF
diff -u b256_exp.hex b256_out.hex

if ! ${NVC:-nvc} --version | grep -q '\[debug\]' && [ -z "${ASAN_OPTIONS:-}" ]; then
  maxrss=$(sed -n 's/.*maxrss:\([0-9][0-9]*\)kB.*/\1/p' run.log | tail -n 1)
  if [ -z "$maxrss" ] || [ "$maxrss" -ge 153600 ]; then
    echo "FAIL: maxrss=${maxrss}kB"
    exit 1
  fi
fi

# Sparse vs dense equivalence on SMALL version
nvc -a -DSMALL $TESTDIR/regress/vlog_sparse_m3_wide.sv
NVC_SPARSE_THRESHOLD=0 nvc -e vlog_sparse_m3_wide -r vlog_sparse_m3_wide 2>&1 \
  | grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' > dense.out
cp w128_out.hex dense_w128.hex
cp b256_out.hex dense_b256.hex
NVC_SPARSE_THRESHOLD=1 nvc -e vlog_sparse_m3_wide -r --stats vlog_sparse_m3_wide > sp_raw.out 2>&1
grep -q "sparse:4/" sp_raw.out
grep -v -E '^\*\* Note:|^\*\* Debug:|^SVSIM-AUTO:|^SVCORE-RT(:|-4S )' sp_raw.out > sparse.out
diff -u dense.out sparse.out
diff -u dense_w128.hex w128_out.hex
diff -u dense_b256.hex b256_out.hex
