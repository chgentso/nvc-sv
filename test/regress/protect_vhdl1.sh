set -xe

# IEEE 1735 VHDL `protect decryption, .vhdp extension, and opaque errors

mk_1735 keygen key.pem 2048 || exit 0

cat > plain_ip.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity secret_vhdl is
   port (
      a : in  std_logic_vector(7 downto 0);
      y : out std_logic_vector(7 downto 0)
   );
end entity;

architecture rtl of secret_vhdl is
   signal sentinel_vhdl_internal : std_logic_vector(7 downto 0);
begin
   sentinel_vhdl_internal <= not a;
   y <= sentinel_vhdl_internal;
end architecture;
EOF

mk_1735 encrypt --key key.pem --lang vhdl --cipher aes256-cbc \
   --key-method rsa-oaep-sha256 --digest sha256 \
   --in plain_ip.vhd --out secret_ip.vhdp

rm -f plain_ip.vhd

cat > tb.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity tb_vhdl is end entity;

architecture sim of tb_vhdl is
   signal a : std_logic_vector(7 downto 0) := x"a5";
   signal y : std_logic_vector(7 downto 0);
begin
   dut : entity work.secret_vhdl port map (a => a, y => y);
   stim : process
   begin
      wait for 1 ns;
      assert y = x"5a" report "mismatch" severity failure;
      a <= x"0f";
      wait for 1 ns;
      assert y = x"f0" report "mismatch2" severity failure;
      report "PASSED";
      wait;
   end process;
end architecture;
EOF

# Without key: clean missing-key error listing advertised owner/name
if nvc --std=08 -a secret_ip.vhdp 2> nokey.txt; then exit 1; fi
grep -q "no matching key for IEEE 1735 protected envelope" nokey.txt
grep -q "TestIP" nokey.txt

# With key via --protect-key: elaborates and simulates identically
nvc --std=08 --protect-key=key.pem -a secret_ip.vhdp tb.vhd -e tb_vhdl -r > out.txt 2>&1
grep -q "PASSED" out.txt

# With key via NVC_PROTECT_KEYS env var
NVC_PROTECT_KEYS=key.pem nvc --std=08 -a secret_ip.vhdp tb.vhd -e tb_vhdl -r > out2.txt 2>&1
grep -q "PASSED" out2.txt

# Opaque diagnostic test: syntax error inside encrypted VHDL must NOT print plaintext
cat > bad_ip.vhd <<'EOF'
entity bad_vhdl is end entity;
architecture rtl of bad_vhdl is
   signal SENTINEL_ERR_LINE_XYZ : integer := "oops";
begin
end architecture;
EOF
mk_1735 encrypt --key key.pem --lang vhdl --in bad_ip.vhd --out bad_ip.vhdp
rm -f bad_ip.vhd
if nvc --std=08 --protect-key=key.pem -a bad_ip.vhdp 2> err.txt; then exit 1; fi
if grep -q "SENTINEL_ERR_LINE_XYZ" err.txt; then exit 1; fi
grep -q "(protected)" err.txt
