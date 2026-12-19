set -xe

# IEEE 1735 artifact leakage audit & --dump refusal

mk_1735 keygen key.pem 2048 || exit 0

cat > ip.sv <<'EOF'
module leak_test_ip (
   input  logic [7:0] a,
   output logic [7:0] y
);
   // SENTINEL_COMMENT_NEVER_LEAK_4411
   logic [7:0] SENTINEL_INTERNAL_NAME_8822;
   assign SENTINEL_INTERNAL_NAME_8822 = a ^ 8'h5a;
   assign y = SENTINEL_INTERNAL_NAME_8822;
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --in ip.sv --out ip.vp
rm -f ip.sv

cat > tb.sv <<'EOF'
module tb_leak;
   logic [7:0] a = 8'h0f;
   logic [7:0] y;
   leak_test_ip u_ip (.a(a), .y(y));
   initial begin
      #1 $finish;
   end
endmodule
EOF

# 1. --preprocess never leaks plaintext or comments
nvc --protect-key=key.pem --preprocess ip.vp > pp.sv
if grep -q "SENTINEL_COMMENT_NEVER_LEAK_4411" pp.sv; then exit 1; fi
if grep -q "SENTINEL_INTERNAL_NAME_8822" pp.sv; then exit 1; fi

# 2. Analyse, elaborate, run with wave dump
nvc --protect-key=key.pem -a ip.vp tb.sv -e tb_leak -r --wave=leak.fst > sim.out 2>&1

# 3. --dump refuses protected unit cleanly
if nvc --dump leak_test_ip > dump.out 2>&1; then
   echo "ERROR: --dump should refuse protected unit"
   exit 1
fi
grep -q "protected" dump.out

# 4. Comment sentinel must NEVER appear in any artifact (work-lib, .elab.mir, FST, stdout/stderr)
for f in work/* leak.fst sim.out dump.out; do
   [ -f "$f" ] || continue
   if grep -a -q "SENTINEL_COMMENT_NEVER_LEAK_4411" "$f"; then
      echo "ERROR: comment sentinel leaked in $f"
      exit 1
   fi
done

# 5. Internal signal name must NEVER appear in FST or fstdump output
fstdump leak.fst > fst.txt
if grep -q "SENTINEL_INTERNAL_NAME_8822" fst.txt; then
   echo "ERROR: internal signal leaked in FST"
   exit 1
fi
