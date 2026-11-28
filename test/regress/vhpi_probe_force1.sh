set -xe

# Force and release of the clock of VHDL RTL islands through a late VHPI
# client (test/vhpi/vhpi_probe.c), with callbacks attached before, during
# and after the force; the clock is forced to 0, 1, X and U over several
# edges, a derived clock is forced and released, and a comb output is
# deposited.  Every island mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

cat >t.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity leaf is
  port (clk : in std_logic; d : in std_logic_vector(3 downto 0);
        q, n : out std_logic_vector(3 downto 0));
end entity;

architecture a of leaf is
  signal cnt : unsigned(3 downto 0) := (others => '0');
  type mem_t is array (0 to 1) of std_logic_vector(3 downto 0);
  signal mem : mem_t := (others => (others => '0'));
begin
  process (clk) begin
    if rising_edge(clk) then
      cnt <= cnt + unsigned(d);
      mem(to_integer(unsigned(d(0 downto 0)))) <= std_logic_vector(cnt);
    end if;
  end process;
  q <= std_logic_vector(cnt xor "0101");
  n <= not std_logic_vector(cnt) xor mem(to_integer(unsigned(d(0 downto 0))));
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity top is end entity;

architecture a of top is
  signal clk, gclk : std_logic := '0';
  signal d : std_logic_vector(3 downto 0) := "0001";
  signal q1, n1, q2, n2 : std_logic_vector(3 downto 0);
begin
  gclk <= clk and d(0);
  u1 : entity work.leaf port map (clk, d, q1, n1);
  u2 : entity work.leaf port map (gclk, d, q2, n2);

  clk <= not clk after 5 ns;

  process (clk) begin
    if falling_edge(clk) then
      d <= std_logic_vector(unsigned(d) + 1);
    end if;
  end process;

  process begin
    wait for 131 ns;
    std.env.finish;
  end process;
end architecture;
EOF

export NVC_PROBE_SCRIPT='12:get:top.u1.cnt;18:force:top.clk:0;19:cb:top.u1.cnt;19:cb:top.u1.q;19:cb:top.n2;31:get:top.u1.cnt;31:get:top.u2.cnt;38:force:top.clk:1;44:get:top.u1.cnt;48:force:top.clk:X;53:get:top.u1.cnt;57:force:top.clk:U;63:get:top.u1.cnt;67:release:top.clk;68:get:top.u1.cnt;80:get:top.u1.cnt;92:cball:;100:scan'
probe_modes vhpi_probe top t.vhd

grep -q 'force :TOP:CLK ok' ref.log
grep -q 'P digest' ref.log
