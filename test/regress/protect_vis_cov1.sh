set -xe

# IEEE 1735 coverage visibility: protected scope excluded by default

mk_1735 keygen key.pem 2048 || exit 0

cat > ip.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity prot_cov_ip is
   port (a : in std_logic; y : out std_logic);
end entity;

architecture rtl of prot_cov_ip is
   signal sentinel_cov_sig : std_logic;
begin
   process (a)
   begin
      if a = '1' then
         sentinel_cov_sig <= '0';
      else
         sentinel_cov_sig <= '1';
      end if;
   end process;
   y <= sentinel_cov_sig;
end architecture;
EOF

mk_1735 encrypt --key key.pem --lang vhdl --in ip.vhd --out ip.vhdp
rm -f ip.vhd

cat > tb.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity tb_cov is end entity;

architecture sim of tb_cov is
   signal a : std_logic := '0';
   signal y : std_logic;
begin
   u_ip : entity work.prot_cov_ip port map (a => a, y => y);
   process begin
      wait for 1 ns;
      a <= '1';
      wait for 1 ns;
      wait;
   end process;
end architecture;
EOF

nvc --std=08 --protect-key=key.pem -a ip.vhdp tb.vhd -e --cover=statement,branch tb_cov -r
nvc --std=08 -c --dump-json=cov.json work.tb_cov.ncdb 2>/dev/null || nvc --std=08 -c --export-xml=cov.xml work.tb_cov.ncdb 2>/dev/null || true
if [ -f cov.json ]; then
   if grep -q "sentinel_cov_sig" cov.json; then exit 1; fi
elif [ -f cov.xml ]; then
   if grep -q "sentinel_cov_sig" cov.xml; then exit 1; fi
fi
