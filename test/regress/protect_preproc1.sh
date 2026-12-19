set -xe

# --preprocess must NEVER emit decrypted plaintext

mk_1735 keygen key.pem 2048 || exit 0

cat > plain.sv <<'EOF'
module preproc_secret;
   logic SENTINEL_PREPROC_PLAIN_9876;
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --in plain.sv --out enc.vp
rm -f plain.sv

nvc --protect-key=key.pem --preprocess enc.vp > pp_out.sv
grep -q "begin_protected" pp_out.sv
grep -q "end_protected" pp_out.sv
if grep -q "SENTINEL_PREPROC_PLAIN_9876" pp_out.sv; then exit 1; fi
if grep -q "preproc_secret" pp_out.sv; then exit 1; fi
