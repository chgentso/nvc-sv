library ieee;
use ieee.std_logic_1164.all;

entity compat0321_m5b_ent is
  generic (DATA_WIDTH : natural := 8;
           TEST_EN : std_logic := '0');
  port (y : out std_logic);
end entity;

architecture rtl of compat0321_m5b_ent is
begin
  y <= '1' when TEST_EN = '1' else '0';
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity compat0321_m5b_wrap is
  generic (TEST_EN : std_logic := '0');
  port (y : out std_logic);
end entity;

architecture rtl of compat0321_m5b_wrap is
  component compat0321_m5b_vchild is
    generic (TEST_EN : std_logic := '0');
    port (y : out std_logic);
  end component;
begin
  u : compat0321_m5b_vchild
    generic map (TEST_EN => TEST_EN)
    port map (y => y);
end architecture;
