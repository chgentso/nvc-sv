set -xe

# Seeded actions of the late-observer probe (test/vhpi/vhpi_probe.c) on a design
# with VHDL RTL islands in a hierarchy: 12 seeds of random reads, value-change
# callbacks registered and removed, and scans, at random times in the middle
# of the run.  Every island mode must log what --rtl-islands=off logs for
# every seed.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

cat >t.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity pv1_leaf is
  port (clk, rst : in std_logic; d : in std_logic_vector(7 downto 0);
        q, x : out std_logic_vector(7 downto 0));
end entity;
architecture a of pv1_leaf is
  signal acc : unsigned(7 downto 0);
  type mem_t is array (0 to 3) of std_logic_vector(7 downto 0);
  signal mem : mem_t;
  signal cnt : integer range 0 to 255;
begin
  process (clk) begin
    if rising_edge(clk) then
      if rst = '1' then acc <= (others => '0'); cnt <= 0;
      else acc <= acc + unsigned(d); cnt <= (cnt + 1) mod 256; end if;
      mem(to_integer(unsigned(d(1 downto 0)))) <= std_logic_vector(acc);
    end if;
  end process;
  q <= std_logic_vector(acc xor x"5a");
  x <= std_logic_vector(unsigned(mem(to_integer(unsigned(d(1 downto 0))))) + 1);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity pv1_mid is
  port (clk, rst : in std_logic; d : in std_logic_vector(7 downto 0);
        y : out std_logic_vector(7 downto 0));
end entity;
architecture a of pv1_mid is
  signal a, b, c : std_logic_vector(7 downto 0);
  signal gclk : std_logic;
begin
  gclk <= clk and d(7);
  u0 : entity work.pv1_leaf port map (clk, rst, d, a, b);
  u1 : entity work.pv1_leaf port map (gclk, rst, a, c, open);
  y <= std_logic_vector(unsigned(a) + unsigned(b) + unsigned(c));
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity top is end entity;
architecture a of top is
  signal clk : std_logic := '0';
  signal rst : std_logic := '1';
  signal d : std_logic_vector(7 downto 0) := x"01";
  signal y : std_logic_vector(7 downto 0);
begin
  m : entity work.pv1_mid port map (clk, rst, d, y);
  clk <= not clk after 5 ns;
  process begin
    wait for 12 ns; rst <= '0';
    for i in 1 to 20 loop
      wait for 10 ns;
      d <= std_logic_vector(resize(unsigned(d) * 3 + 1, 8));
    end loop;
    wait for 1 ns;
    std.env.finish;
  end process;
end architecture;
EOF

export NVC_PROBE_DRIVE=0
PROBE_SEEDS="1 2 3 4 5 6 7 8 9 10 11 12"
probe_modes vhpi_probe top t.vhd

grep -q '^=== seed 12' ref.log
test "$(grep -c '^P digest' ref.log)" = 12
