set -xe

# VHDL external names to signals of RTL islands that are bound late: the
# names are evaluated by a process at 33 ns, 62 ns and later, after the
# islands have been running for a while, and a process waits on one of
# them, with the history attributes of one of them.  What the process reads and when it wakes must be the same in every
# island mode.

. "$TESTDIR/regress/probe_common.sh"
PROBE_STD=--std=2008

cat >t.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity leaf is
  port (clk : in std_logic; d : in unsigned(3 downto 0);
        q, n : out unsigned(3 downto 0));
end entity;

architecture a of leaf is
  signal cnt : unsigned(3 downto 0) := (others => '0');
  type mem_t is array (0 to 1) of unsigned(3 downto 0);
  signal mem : mem_t := (others => (others => '0'));
begin
  process (clk) begin
    if rising_edge(clk) then
      cnt <= cnt + d;
      mem(to_integer(d(0 downto 0))) <= cnt;
    end if;
  end process;
  q <= cnt xor "0101";
  n <= not cnt + mem(to_integer(d(0 downto 0)));
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity top is end entity;

architecture a of top is
  signal clk, gclk : std_logic := '0';
  signal d : unsigned(3 downto 0) := "0001";
  signal q1, n1, q2, n2 : unsigned(3 downto 0);
begin
  gclk <= clk and d(0);
  u1 : entity work.leaf port map (clk, d, q1, n1);
  u2 : entity work.leaf port map (gclk, d, q2, n2);

  clk <= not clk after 5 ns;

  process (clk) begin
    if falling_edge(clk) then
      d <= d + 1;
    end if;
  end process;

  process
    alias c1 is << signal .top.u1.cnt : unsigned(3 downto 0) >>;
    alias n2x is << signal .top.u2.n : unsigned(3 downto 0) >>;
  begin
    wait for 33 ns;
    report "c1=" & to_hstring(c1) & " n2=" & to_hstring(n2x);
    wait for 29 ns;
    report "c1=" & to_hstring(c1) & " q2=" & to_hstring(<< signal .top.q2 : unsigned(3 downto 0) >>);
    wait for 40 ns;
    report "c1=" & to_hstring(c1) & " gclk=" & std_logic'image(<< signal .top.gclk : std_logic >>)
      & " last=" & to_hstring(c1'last_value) & " age=" & time'image(c1'last_event)
      & " stable=" & boolean'image(c1'stable(3 ns));
    wait for 31 ns;
    std.env.finish;
  end process;

  process
    alias c2 is << signal .top.u2.cnt : unsigned(3 downto 0) >>;
  begin
    wait for 47 ns;
    for i in 1 to 6 loop
      wait on c2;
      report "c2 changed to " & to_hstring(c2);
    end loop;
    wait;
  end process;
end architecture;
EOF

probe_modes none top t.vhd

grep -q 'c1=' ref.log
grep -q 'c2 changed to' ref.log
