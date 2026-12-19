set -xe

# IEEE 1735 wave visibility: ports + explicit viewport visible, internals hidden

mk_1735 keygen key.pem 2048 || exit 0

cat > rights.txt <<'EOF'
begin_commonblock
control decryption = (activity == "simulation")
viewport = (object = "vp_tap", access = "read")
end_commonblock
EOF

cat > ip.sv <<'EOF'
module prot_wave_ip (
   input  logic [7:0] port_a,
   output logic [7:0] port_y
);
   logic [7:0] secret_wave_sig;
   logic [7:0] vp_tap;
   assign secret_wave_sig = port_a ^ 8'ha5;
   assign vp_tap = ~port_a;
   assign port_y = secret_wave_sig;
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --rights-file rights.txt \
   --in ip.sv --out ip.vp
rm -f ip.sv

cat > tb.sv <<'EOF'
module tb_wave;
   logic [7:0] tb_a = 8'h12;
   logic [7:0] tb_y;
   prot_wave_ip u_ip (.port_a(tb_a), .port_y(tb_y));
   initial begin
      #1 tb_a = 8'h34;
      #1 $finish;
   end
endmodule
EOF

nvc --protect-key=key.pem -a ip.vp tb.sv -e tb_wave -r --wave=out.fst
fstdump out.fst > dump.txt

grep -q "tb_a" dump.txt
grep -q "port_a" dump.txt
grep -q "port_y" dump.txt
grep -q "vp_tap" dump.txt
if grep -q "secret_wave_sig" dump.txt; then
   echo "ERROR: internal protected signal leaked to FST!"
   exit 1
fi
