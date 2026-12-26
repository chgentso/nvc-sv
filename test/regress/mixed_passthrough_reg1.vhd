library ieee;
use ieee.std_logic_1164.all;

entity mixed_passthrough_reg1_leaf is
  port (
    a : in  std_logic_vector(7 downto 0);
    y : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mixed_passthrough_reg1_leaf is
begin
  y <= not a;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity mixed_passthrough_reg1 is
end entity;

architecture sim of mixed_passthrough_reg1 is
  signal a, y : std_logic_vector(7 downto 0) := x"5A";
begin
  dut : entity work.mixed_passthrough_reg1_mid
    port map (a => a, y => y);
  process
  begin
    wait for 1 ns;
    assert y = x"A5" report "FAIL y" severity failure;
    report "MIXED_PASSTHROUGH_REG_PASSED";
    wait;
  end process;
end architecture;
