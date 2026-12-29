set -xe

# R32-1: Enforce IEEE 1735 rights on SV hierarchical refs, VHDL external names,
# netlist export, and formal RTLIL export.

mk_1735 keygen key.pem 2048 || exit 0

cat > rights.txt <<'EOF'
begin_commonblock
control decryption = (activity == "simulation")
viewport = (object = "vp_tap", access = "read")
end_commonblock
EOF

cat > ip.sv <<'EOF'
module prot_sub (input logic [7:0] a, output logic [7:0] y);
   logic [7:0] sub_secret;
   assign sub_secret = a ^ 8'h3c;
   assign y = sub_secret;
endmodule

module prot_vis (input logic [7:0] port_a, output logic [7:0] port_y);
   logic [7:0] secret_sig;
   logic [7:0] vp_tap;
   logic [7:0] sub_y;
   prot_sub u_sub (.a(port_a), .y(sub_y));
   assign secret_sig = port_a ^ 8'ha5;
   assign vp_tap = ~port_a;
   // Internal self-reference inside the same protected envelope must remain allowed
   assign port_y = secret_sig;
   initial begin
      #0 if (u_sub.sub_secret !== (8'h12 ^ 8'h3c))
         $display("SELF_REF_CHECK");
   end
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --rights-file rights.txt \
   --in ip.sv --out ip.vp
rm -f ip.sv

cat > tb_bad.sv <<'EOF'
module tb_bad;
   logic [7:0] a = 8'h12, y;
   prot_vis u_ip (.port_a(a), .port_y(y));
   initial begin
      #1 $display("secret=%h", u_ip.secret_sig);
      $finish;
   end
endmodule
EOF

cat > tb_child_bad.sv <<'EOF'
module tb_child_bad;
   logic [7:0] a = 8'h12, y;
   prot_vis u_ip (.port_a(a), .port_y(y));
   initial begin
      #1 $display("sub=%h", u_ip.u_sub.sub_secret);
      $finish;
   end
endmodule
EOF

cat > tb_ok.sv <<'EOF'
module tb_ok;
   logic [7:0] a = 8'h12, y;
   prot_vis u_ip (.port_a(a), .port_y(y));
   initial begin
      #1;
      if (u_ip.port_y !== 8'hb7) begin
         $display("FAIL: port_y=%h", u_ip.port_y);
         $fatal(1, "bad port_y");
      end
      if (u_ip.vp_tap !== 8'hed) begin
         $display("FAIL: vp_tap=%h", u_ip.vp_tap);
         $fatal(1, "bad vp_tap");
      end
      $display("PROT_HIER_OK");
      $finish;
   end
endmodule
EOF

nvc --std=2019 --protect-key=key.pem -a ip.vp tb_ok.sv tb_bad.sv tb_child_bad.sv
nvc --std=2019 --protect-key=key.pem -e tb_ok -r > ok.out 2>&1
grep -q "PROT_HIER_OK" ok.out

if nvc --std=2019 --protect-key=key.pem -e tb_bad > bad.out 2>&1; then
   echo "FAIL: hier ref to hidden protected signal should fail"
   cat bad.out
   exit 1
fi
grep -qi "protected" bad.out

if nvc --std=2019 --protect-key=key.pem -e tb_child_bad > child_bad.out 2>&1; then
   echo "FAIL: hier ref into child of protected scope should fail"
   cat child_bad.out
   exit 1
fi
grep -qi "protected" child_bad.out

# Netlist export must refuse protected top without full visibility
nvc --std=2019 --protect-key=key.pem -e prot_vis
if nvc --std=2019 --protect-key=key.pem --netlist --output=net.json prot_vis > net.out 2>&1; then
   echo "FAIL: --netlist should refuse protected top"
   cat net.out
   exit 1
fi
grep -qi "protected" net.out

# Netlist export of unprotected wrapper must blackbox protected instance
nvc --std=2019 --protect-key=key.pem --netlist --output=tb_net.json tb_ok
if grep -q "secret_sig" tb_net.json; then
   echo "FAIL: secret_sig leaked in wrapper netlist"
   exit 1
fi

# Formal RTLIL export must refuse protected top
if nvc --std=2019 --protect-key=key.pem --emit-formal-rtlil=out.il prot_vis > fm.out 2>&1; then
   echo "FAIL: --emit-formal-rtlil should refuse protected top"
   cat fm.out
   exit 1
fi
grep -qi "protected" fm.out

# VHDL external name to hidden protected VHDL signal must fail
cat > v_ip.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity v_prot_ip is
   port (a : in std_logic; y : out std_logic);
end entity;
architecture rtl of v_prot_ip is
   signal secret_v : std_logic := '1';
begin
   y <= a xor secret_v;
end architecture;
EOF
mk_1735 encrypt --key key.pem --lang vhdl --rights-file rights.txt \
   --in v_ip.vhd --out v_ip.vhdp
rm -f v_ip.vhd

cat > v_tb.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity v_tb is end entity;
architecture sim of v_tb is
   signal a : std_logic := '0';
   signal y : std_logic;
begin
   u_ip : entity work.v_prot_ip port map (a => a, y => y);
   process
      alias s is << signal .v_tb.u_ip.secret_v : std_logic >>;
   begin
      wait for 1 ns;
      report std_logic'image(s);
      wait;
   end process;
end architecture;
EOF
nvc --std=2008 --protect-key=key.pem -a v_ip.vhdp v_tb.vhd -e v_tb
if nvc --std=2008 --protect-key=key.pem -r v_tb > v_out.txt 2>&1; then
   echo "FAIL: VHDL external name to hidden protected signal should fail"
   cat v_out.txt
   exit 1
fi
grep -qi "protected" v_out.txt
