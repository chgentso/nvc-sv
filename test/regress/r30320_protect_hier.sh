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

# Finding #5: VHDL external name to nonexistent signal in protected IP must fail
# with protected error (no existence oracle).
cat > v_tb_oracle.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity v_tb_oracle is end entity;
architecture sim of v_tb_oracle is
   signal a : std_logic := '0';
   signal y : std_logic;
begin
   u_ip : entity work.v_prot_ip port map (a => a, y => y);
   process
      alias s is << signal .v_tb_oracle.u_ip.does_not_exist : std_logic >>;
   begin
      wait for 1 ns;
      report std_logic'image(s);
      wait;
   end process;
end architecture;
EOF
nvc --std=2008 --protect-key=key.pem -a v_tb_oracle.vhd -e v_tb_oracle
if nvc --std=2008 --protect-key=key.pem -r v_tb_oracle > v_or.txt 2>&1; then
   echo "FAIL: VHDL external name existence oracle should fail"
   cat v_or.txt
   exit 1
fi
grep -qi "protected" v_or.txt

# Finding #2: cross-envelope SV bind to internal protected signal must fail
cat > chk_bad.sv <<'EOF'
module chk_bad (input logic [7:0] s);
   always @* if (s === 8'hxx) ;
endmodule
bind prot_vis chk_bad u_chk (.s(secret_sig));
EOF
if nvc --std=2019 --protect-key=key.pem -a chk_bad.sv -e tb_ok > bind_bad.out 2>&1; then
   echo "FAIL: bind to hidden protected signal should fail"
   cat bind_bad.out
   exit 1
fi
grep -qi "protected" bind_bad.out

# Finding #4: defparam targeting protected module parameter must fail
cat > tb_defp.sv <<'EOF'
module tb_defp;
   logic [7:0] a = 8'h12, y;
   prot_vis u_ip (.port_a(a), .port_y(y));
   defparam u_ip.u_sub.P = 1;
endmodule
EOF
if nvc --std=2019 --protect-key=key.pem -a tb_defp.sv -e tb_defp > defp.out 2>&1; then
   echo "FAIL: multi-hop defparam into protected scope should fail"
   cat defp.out
   exit 1
fi
grep -qi "protected" defp.out

# Finding #3: multi-hop SV hier ref through protected VHDL hierarchy must fail
cat > v_sub.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity v_unprot_sub is
   port (a : in std_logic; y : out std_logic);
end entity;
architecture rtl of v_unprot_sub is
   signal sub_s : std_logic := '0';
begin
   y <= a xor sub_s;
end architecture;
EOF
cat > v_hier.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity v_prot_hier is
   port (a : in std_logic; y : out std_logic);
end entity;
architecture rtl of v_prot_hier is
begin
   u_sub : entity work.v_unprot_sub port map (a => a, y => y);
end architecture;
EOF
mk_1735 encrypt --key key.pem --lang vhdl --rights-file rights.txt \
   --in v_hier.vhd --out v_hier.vhdp
rm -f v_hier.vhd
cat > tb_vhier_bad.sv <<'EOF'
module tb_vhier_bad;
   logic a = 1'b0, y;
   v_prot_hier u_vh (.a(a), .y(y));
   initial begin
      #1 $display("s=%b", u_vh.u_sub.sub_s);
      $finish;
   end
endmodule
EOF
nvc --std=2019 --protect-key=key.pem -a v_sub.vhd v_hier.vhdp tb_vhier_bad.sv
if nvc --std=2019 --protect-key=key.pem -e tb_vhier_bad > vhier.out 2>&1; then
   echo "FAIL: multi-hop SV hier ref through protected VHDL block should fail"
   cat vhier.out
   exit 1
fi
grep -qi "protected" vhier.out

# Finding #5: partial-file encrypted module must be refused by --dump and
# --emit-formal-rtlil
cat > partial_secret.sv <<'EOF'
   logic [7:0] p_secret;
   assign p_secret = a ^ 8'h55;
   assign y = p_secret;
EOF
mk_1735 encrypt --key key.pem --lang sv --rights-file rights.txt \
   --in partial_secret.sv --out partial_secret.vp
rm -f partial_secret.sv
{
   echo 'module partial_mod (input logic [7:0] a, output logic [7:0] y);'
   cat partial_secret.vp
   echo 'endmodule'
} > partial_mod.sv
nvc --std=2019 --protect-key=key.pem -a partial_mod.sv
if nvc --std=2019 --protect-key=key.pem --dump partial_mod > pdump.out 2>&1; then
   echo "FAIL: --dump should refuse partially encrypted module"
   cat pdump.out
   exit 1
fi
grep -qi "protected" pdump.out
if nvc --std=2019 --protect-key=key.pem --emit-formal-rtlil=pm.il partial_mod > pfm.out 2>&1; then
   echo "FAIL: --emit-formal-rtlil should refuse partially encrypted module"
   cat pfm.out
   exit 1
fi
grep -qi "protected" pfm.out

# Bug #2a: bind with unrecognized identifier into protected module must fail
# closed with protected error (no implicit-net existence oracle).
cat > spy_2a.sv <<'EOF'
module spy_2a (input logic [7:0] s);
   always @* if (s === 8'hxx) ;
endmodule
bind prot_vis spy_2a u_spy2a (.s(does_not_exist_99));
EOF
nvc --std=2019 --work=work_2a --protect-key=key.pem -a ip.vp tb_ok.sv spy_2a.sv
if nvc --std=2019 --work=work_2a --protect-key=key.pem -e tb_ok > b2a.out 2>&1; then
   echo "FAIL: bind with nonexistent identifier should fail closed"
   cat b2a.out
   exit 1
fi
grep -qi "protected" b2a.out

# Bug #2b: module-wide bind into unencrypted child submodule inside a
# !PROT_R_CHILD_VISIBLE protected parent must fail.
cat > unprot_child_2b.sv <<'EOF'
module unprot_child_2b (input logic [7:0] a, output logic [7:0] y);
   assign y = a ^ 8'h11;
endmodule
EOF
cat > prot_wrap_2b.sv <<'EOF'
module prot_wrap_2b (input logic [7:0] a, output logic [7:0] y);
   unprot_child_2b u_c (.a(a), .y(y));
endmodule
EOF
mk_1735 encrypt --key key.pem --lang sv --rights-file rights.txt \
   --in prot_wrap_2b.sv --out prot_wrap_2b.vp
rm -f prot_wrap_2b.sv
cat > tb_2b.sv <<'EOF'
module spy_2b (input logic [7:0] a);
   always @* if (a === 8'hxx) ;
endmodule
bind unprot_child_2b spy_2b u_spy2b (.a(a));
module tb_2b;
   logic [7:0] a = 8'h22, y;
   prot_wrap_2b u_w (.a(a), .y(y));
endmodule
EOF
nvc --std=2019 --work=work_2b --protect-key=key.pem \
   -a unprot_child_2b.sv prot_wrap_2b.vp tb_2b.sv
if nvc --std=2019 --work=work_2b --protect-key=key.pem -e tb_2b > b2b.out 2>&1; then
   echo "FAIL: module-wide bind into child of protected parent should fail"
   cat b2b.out
   exit 1
fi
grep -qi "protected" b2b.out

# Bug #2c: VLOG_F_FROM_BIND hier ref into child port must fail
cat > spy_2c.sv <<'EOF'
module spy_2c (input logic [7:0] s);
   always @* if (s === 8'hxx) ;
endmodule
bind prot_vis spy_2c u_spy2c (.s(u_sub.a));
EOF
nvc --std=2019 --work=work_2c --protect-key=key.pem -a ip.vp tb_ok.sv spy_2c.sv
if nvc --std=2019 --work=work_2c --protect-key=key.pem -e tb_ok > b2c.out 2>&1; then
   echo "FAIL: bind hier ref to hidden child port should fail"
   cat b2c.out
   exit 1
fi
grep -qi "protected" b2c.out

# Bug #2d + portless bind: wildcard bind (.*) on non-ANSI ports must succeed
# for declared ports, fail for hidden internal signals, and portless bind must
# not crash on frozen bind arenas.
cat > prot_nonansi.sv <<'EOF'
module prot_nonansi (port_a, port_y);
   input [7:0] port_a;
   output [7:0] port_y;
   wire [7:0] port_a;
   wire [7:0] port_y;
   logic [7:0] secret_na;
   assign secret_na = port_a ^ 8'h5a;
   assign port_y = secret_na;
endmodule
EOF
mk_1735 encrypt --key key.pem --lang sv --rights-file rights.txt \
   --in prot_nonansi.sv --out prot_nonansi.vp
rm -f prot_nonansi.sv

cat > tb_na_ok.sv <<'EOF'
module spy_na_ok (input logic [7:0] port_a, input logic [7:0] port_y);
   initial begin
      #1 if (port_a === 8'h12 && port_y === (8'h12 ^ 8'h5a))
         $display("NONANSI_WILDCARD_OK");
   end
endmodule
module spy_portless ();
   initial #1 $display("PORTLESS_BIND_OK");
endmodule
bind prot_nonansi spy_na_ok u_na_ok (.*);
bind prot_nonansi spy_portless u_pl ();
module tb_na_ok;
   logic [7:0] a = 8'h12, y;
   prot_nonansi u_na (.port_a(a), .port_y(y));
   initial #2 $finish;
endmodule
EOF
nvc --std=2019 --work=work_2d_ok --protect-key=key.pem -a prot_nonansi.vp tb_na_ok.sv
nvc --std=2019 --work=work_2d_ok --protect-key=key.pem -e tb_na_ok -r > b2d_ok.out 2>&1
grep -q "NONANSI_WILDCARD_OK" b2d_ok.out
grep -q "PORTLESS_BIND_OK" b2d_ok.out

cat > tb_na_bad.sv <<'EOF'
module spy_na_bad (input logic [7:0] secret_na);
   always @* if (secret_na === 8'hxx) ;
endmodule
bind prot_nonansi spy_na_bad u_na_bad (.*);
module tb_na_bad;
   logic [7:0] a = 8'h12, y;
   prot_nonansi u_na (.port_a(a), .port_y(y));
endmodule
EOF
nvc --std=2019 --work=work_2d_bad --protect-key=key.pem -a prot_nonansi.vp tb_na_bad.sv
if nvc --std=2019 --work=work_2d_bad --protect-key=key.pem -e tb_na_bad > b2d_bad.out 2>&1; then
   echo "FAIL: wildcard bind to hidden non-ANSI internal signal should fail"
   cat b2d_bad.out
   exit 1
fi
grep -qi "protected" b2d_bad.out

# Bug #3: cleartext-entity / encrypted-architecture VHDL record signal must
# not bypass protection in SV hierarchical ref.
cat > v_rec_ent.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
package v_rec_pkg is
   type secret_rec_t is record
      f : std_logic_vector(7 downto 0);
   end record;
end package;

library ieee;
use ieee.std_logic_1164.all;
use work.v_rec_pkg.all;
entity v_rec_ip is
   port (d : in std_logic_vector(7 downto 0); q : out std_logic_vector(7 downto 0));
end entity;
EOF

cat > v_rec_arch.vhd <<'EOF'
architecture rtl of v_rec_ip is
   signal secret_rec : secret_rec_t := (f => x"a5");
begin
   q <= d xor secret_rec.f;
end architecture;
EOF
mk_1735 encrypt --key key.pem --lang vhdl --rights-file rights.txt \
   --in v_rec_arch.vhd --out v_rec_arch.vhdp
rm -f v_rec_arch.vhd

cat > tb_vrec_bad.sv <<'EOF'
module tb_vrec_bad;
   logic [7:0] d = 8'h12, q;
   v_rec_ip u_vr (.d(d), .q(q));
   initial begin
      #1 $display("rec=%h", u_vr.secret_rec.f);
      $finish;
   end
endmodule
EOF
nvc --std=2019 --work=work_rec --protect-key=key.pem \
   -a v_rec_ent.vhd v_rec_arch.vhdp tb_vrec_bad.sv
if nvc --std=2019 --work=work_rec --protect-key=key.pem -e tb_vrec_bad > vrec.out 2>&1; then
   echo "FAIL: SV hier ref to VHDL record signal in encrypted arch should fail"
   cat vrec.out
   exit 1
fi
grep -qi "protected" vrec.out
