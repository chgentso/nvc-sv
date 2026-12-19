set -xe

# Mixed VHDL + encrypted SV core

mk_1735 keygen key.pem 2048 || exit 0

cat > core.sv <<'EOF'
module enc_core (
   input  logic [7:0] a,
   output logic [7:0] y
);
   logic [7:0] sentinel_mixed_secret;
   assign sentinel_mixed_secret = a ^ 8'h3c;
   assign y = sentinel_mixed_secret;
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --cipher aes256-cbc \
   --in core.sv --out core.vp
rm -f core.sv

cat > top.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity mixed_top is end entity;

architecture sim of mixed_top is
   component enc_core is
      port (
         a : in  std_logic_vector(7 downto 0);
         y : out std_logic_vector(7 downto 0)
      );
   end component;
   signal a : std_logic_vector(7 downto 0) := x"aa";
   signal y : std_logic_vector(7 downto 0);
begin
   u : enc_core port map (a => a, y => y);
   process
   begin
      wait for 1 ns;
      assert y = x"96" report "bad mixed output" severity failure;
      report "PASSED";
      wait;
   end process;
end architecture;
EOF

nvc --std=08 --protect-key=key.pem -a core.vp top.vhd -e mixed_top -r > out.txt 2>&1
grep -q "PASSED" out.txt
