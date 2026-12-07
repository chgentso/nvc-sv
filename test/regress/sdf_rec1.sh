set -xe

# The text form of the SDF annotation records: loaded with --sdf-records at
# elaboration and dumped with --dump-sdf-records.  One to six delay values
# are expanded to the twelve transitions (IEEE 1800-2017 Tables 30-2 and
# 30-3), increments and the absence of a value are kept.

cat >rec1.v <<'EOF2'
module rcell (output y, input a);
  assign y = a;
  specify
    (a => y) = 1;
  endspecify
endmodule

module rec1;
  reg a = 0;
  wire y;
  rcell u1 (.y(y), .a(a));
endmodule
EOF2

cat >rec1.txt <<'EOF2'
# comment
I rec1.u1
P 0 - - A 10 20
P 0 0 0 I 1 2 3 4 5 6
U 0 % 50 80
T 1 I - 25
I rec1.u1
D - A 100 200 300
EOF2

cat >gold.txt <<'EOF2'
I rec1.u1
P 0 - - A 10 20 10 10 20 20 10 10 20 20 20 10
P 0 0 0 I 1 2 3 4 5 6 1 4 2 6 5 4
U 0 % 50 80
T 1 I - 25
D - A 100 200 300 100 300 200 100 100 200 200 300 100
EOF2

nvc --work=w -a rec1.v -e --sdf-records=rec1.txt --dump-sdf-records rec1 \
    >out.txt
diff -u gold.txt out.txt

# A malformed file is an error
printf 'I rec1.u1\nP 0 - - A 1 2 3 4\n' >bad.txt
! nvc --work=w -e --sdf-records=bad.txt rec1 2>err.txt
grep 'bad.txt:2: expected 1, 2, 3, 6 or 12 delay values but have 4' err.txt
