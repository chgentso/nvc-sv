library ieee;
use ieee.std_logic_1164.all;

entity mixed_inout_vecfb_mid is
  port (p : inout std_logic_vector(1 downto 0) := (others => 'Z'));
end entity;

architecture a of mixed_inout_vecfb_mid is
  component mixed_inout_vecfb_lo is
    port (p : inout std_logic_vector(1 downto 0));
  end component;
begin
  u: mixed_inout_vecfb_lo port map (p => p);
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity mixed_inout_vecfb_leaf is
  port (p : inout std_logic_vector(1 downto 0) := (others => 'Z'));
end entity;

architecture a of mixed_inout_vecfb_leaf is
begin
  p(0) <= to_x01z(p(1));
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity mixed_inout_vecfb_vtop is
end entity;

architecture a of mixed_inout_vecfb_vtop is
  component mixed_inout_vecfb_smid is
    port (p : inout std_logic_vector(1 downto 0));
  end component;
  signal n : std_logic_vector(1 downto 0) := (others => 'Z');
begin
  u: mixed_inout_vecfb_smid port map (p => n);
  process begin
    wait for 10 ns;
    n(1) <= '1';
    wait for 10 ns;
    assert n = "11" report "FAIL v2: n=" & to_string(n) severity failure;
    n(1) <= '0';
    wait for 10 ns;
    assert n = "00" report "FAIL v2b: n=" & to_string(n) severity failure;
    report "PASSED_V2";
    wait;
  end process;
end architecture;
