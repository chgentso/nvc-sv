set -xe

pwd
which nvc

cat >a.v <<EOF
module multicmd2_a;
  initial \$display("first");
endmodule
EOF

cat >b.v <<EOF
module multicmd2_b;
  initial \$display("second");
endmodule
EOF

nvc -a a.v -e multicmd2_a -a b.v -e multicmd2_b -r >out.txt 2>&1 || { cat out.txt; exit 1; }
grep -q second out.txt
if grep -q first out.txt; then exit 1; fi
