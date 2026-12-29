set -xe

# R32-4: Deeply nested or malformed IEEE 1735 rights expressions must fail
# cleanly with a syntax error instead of overflowing the stack.

python3 -c '
d = 100000
with open("deep_paren.vp", "w") as f:
    f.write("`pragma protect begin_protected\n")
    f.write("`pragma protect data_method = \"aes128-cbc\"\n")
    f.write("`pragma protect data_block\nAAAA\n")
    f.write("`pragma protect rights_block\n")
    f.write("`pragma protect control decryption = " + "("*d + "false" + ")"*d + "\n")
    f.write("`pragma protect end_rights_block\n")
    f.write("`pragma protect end_protected\n")
with open("deep_not.vp", "w") as f:
    f.write("`pragma protect begin_protected\n")
    f.write("`pragma protect data_method = \"aes128-cbc\"\n")
    f.write("`pragma protect data_block\nAAAA\n")
    f.write("`pragma protect rights_block\n")
    f.write("`pragma protect control decryption = " + "!"*d + "false\n")
    f.write("`pragma protect end_rights_block\n")
    f.write("`pragma protect end_protected\n")
with open("trailing.vp", "w") as f:
    f.write("`pragma protect begin_protected\n")
    f.write("`pragma protect data_method = \"aes128-cbc\"\n")
    f.write("`pragma protect data_block\nAAAA\n")
    f.write("`pragma protect rights_block\n")
    f.write("`pragma protect control decryption = true garbage_token\n")
    f.write("`pragma protect end_rights_block\n")
    f.write("`pragma protect end_protected\n")
'

for f in deep_paren.vp deep_not.vp trailing.vp; do
   if nvc --std=2019 -a "$f" > out.txt 2>&1; then
      echo "FAIL: $f should fail"
      cat out.txt
      exit 1
   fi
   if grep -qi "requires a build with mbedTLS" out.txt; then exit 0; fi
   if grep -qi "stack overflow" out.txt; then
      echo "FAIL: $f overflowed stack"
      cat out.txt
      exit 1
   fi
   grep -qi "invalid IEEE 1735 control expression" out.txt
done

# Finding #8: malformed control without '=' / unclosed quote must fail closed;
# inline trailing comments on control lines must be stripped.
cat > bad_ctrl.vp <<'EOF'
`pragma protect begin_protected
`pragma protect data_method = "aes128-cbc"
`pragma protect data_block
AAAA
`pragma protect rights_block
`pragma protect control decryption
`pragma protect end_rights_block
`pragma protect end_protected
EOF
if nvc --std=2019 -a bad_ctrl.vp > out.txt 2>&1; then
   echo "FAIL: bad_ctrl.vp should fail"
   cat out.txt
   exit 1
fi
grep -qi "invalid IEEE 1735 control" out.txt

cat > unclosed_quote.vp <<'EOF'
`pragma protect begin_protected
`pragma protect data_method = "aes128-cbc"
`pragma protect data_block
AAAA
`pragma protect rights_block
`pragma protect control decryption = (activity == "simulation)
`pragma protect end_rights_block
`pragma protect end_protected
EOF
if nvc --std=2019 -a unclosed_quote.vp > out.txt 2>&1; then
   echo "FAIL: unclosed_quote.vp should fail"
   cat out.txt
   exit 1
fi
grep -qi "invalid IEEE 1735 control expression" out.txt

cat > inline_cmt.vp <<'EOF'
`pragma protect begin_protected
`pragma protect data_method = "aes128-cbc"
`pragma protect data_block
AAAA
`pragma protect rights_block
`pragma protect control decryption = false // trailing comment
`pragma protect end_rights_block
`pragma protect end_protected
EOF
if nvc --std=2019 -a inline_cmt.vp > out.txt 2>&1; then
   echo "FAIL: inline_cmt.vp should fail"
   cat out.txt
   exit 1
fi
if grep -qi "invalid IEEE 1735 control" out.txt; then
   echo "FAIL: inline comment was not stripped on control line"
   cat out.txt
   exit 1
fi
