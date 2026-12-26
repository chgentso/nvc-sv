library ieee;
use ieee.std_logic_1164.all;

entity mixed_kwports1 is
end entity;

architecture sim of mixed_kwports1 is
  component mixed_kwports1_sub is
    port (
      \next\ : in std_logic;
      \In\   : in std_logic;
      \in_\  : in std_logic_vector(3 downto 0);
      \out\  : out std_logic_vector(3 downto 0);
      both   : out std_logic
    );
  end component;
  signal nx, upper, both : std_logic := '0';
  signal i, o : std_logic_vector(3 downto 0) := x"0";
begin
  dut : mixed_kwports1_sub
    port map (\next\ => nx, \In\ => upper, \in_\ => i, \out\ => o, both => both);
  process
  begin
    nx <= '1';
    upper <= '1';
    i <= x"5";
    wait for 1 ns;
    assert o = x"6" report "FAIL out" severity failure;
    assert both = '1' report "FAIL both 1" severity failure;
    upper <= '0';
    wait for 1 ns;
    assert both = '0' report "FAIL both 0" severity failure;
    report "MIXED_KWPORTS_PASSED";
    wait;
  end process;
end architecture;
