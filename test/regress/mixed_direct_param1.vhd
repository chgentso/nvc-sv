library ieee;
use ieee.std_logic_1164.all;

entity mixed_direct_param1 is
end entity;

architecture sim of mixed_direct_param1 is
  signal d12, q12 : std_logic_vector(11 downto 0) := x"A5A";
  signal d8,  q8  : std_logic_vector(7 downto 0)  := x"3C";
  signal info1, info2 : std_logic_vector(7 downto 0);
begin
  u_def : entity work.mixed_direct_param1_sub
    port map (
      din      => d12,
      dout     => q12,
      unused_o => open,
      info_o   => info1
    );

  u_ovr : entity work.mixed_direct_param1_sub
    generic map (W => 8)
    port map (
      din      => d8,
      dout     => q8,
      unused_o => open,
      info_o   => info2
    );

  process
  begin
    wait for 1 ns;
    assert q12 = x"5A5" report "FAIL q12" severity failure;
    assert info1 = x"18" report "FAIL info1" severity failure;
    assert q8 = x"C3" report "FAIL q8" severity failure;
    assert info2 = x"10" report "FAIL info2" severity failure;
    report "MIXED_DIRECT_PARAM_PASSED";
    wait;
  end process;
end architecture;
