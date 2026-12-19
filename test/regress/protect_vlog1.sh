set -xe

# IEEE 1735 Verilog/SV `pragma protect decryption, .vp extension,
# disabled `ifdef skip, internal `define/`ifdef, and SV engine parity

mk_1735 keygen key.pem 2048 || exit 0

cat > plain_ip.sv <<'EOF'
`define INV_VAL(x) (~(x))
module secret_sv (
   input  logic [7:0] a,
   output logic [7:0] y
);
   logic [7:0] sentinel_sv_internal;
`ifdef ALWAYS_OFF_MACRO
   assign y = 8'h00;
`else
   assign sentinel_sv_internal = `INV_VAL(a);
   assign y = sentinel_sv_internal;
`endif
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --cipher aes128-cbc \
   --key-method rsa --digest sha256 \
   --in plain_ip.sv --out secret_ip.vp

rm -f plain_ip.sv

# Disabled `ifdef containing an encrypted IP must NOT require a key
cat > ifdef_off.sv <<'EOF'
`ifdef NEVER_DEFINED
EOF
cat secret_ip.vp >> ifdef_off.sv
cat >> ifdef_off.sv <<'EOF'
`endif
module ifdef_ok;
endmodule
EOF
nvc -a ifdef_off.sv

cat > tb.sv <<'EOF'
module tb_sv;
   logic [7:0] a = 8'ha5;
   logic [7:0] y;
   secret_sv dut (.a(a), .y(y));
   initial begin
      #1;
      if (y !== 8'h5a) $fatal(1, "mismatch1: %02x", y);
      a = 8'h0f;
      #1;
      if (y !== 8'hf0) $fatal(1, "mismatch2: %02x", y);
      $display("PASSED");
      $finish;
   end
endmodule
EOF

for eng in auto islands fast core; do
   nvc --sv-engine=$eng --protect-key=key.pem -a secret_ip.vp tb.sv -e tb_sv -r > out_$eng.txt
   grep -q "PASSED" out_$eng.txt
done
