set -xe

# A VHPI client (test/vhpi/vhpi_probe.c) attaches to VHDL RTL islands after
# the simulation has started: reads of registers, combinational outputs and
# a memory-like array that no one observes, value-change callbacks
# registered mid-run on island registers and comb outputs and removed again,
# and a viewer attaching to the whole design.  Every island mode must log
# what --rtl-islands=off logs.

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

export NVC_PROBE_SCRIPT='12:get:top.u1.cnt;12:get:top.q2;19:cb:top.u1.cnt;19:cb:top.u1.q;19:cb:top.n2;31:get:top.u1.n;38:get:top.gclk;44:get:top.u2.cnt;52:uncb:top.u1.q;58:cball:;66:get:top.u2.q;70:scan;76:uncball:;84:uncb:top.n2;86:cb:top.u2.cnt;100:scan'
probe_modes vhpi_probe top t.vhd

grep -q 'P [0-9]* cb :TOP:U1:CNT' ref.log
grep -q 'P digest' ref.log
