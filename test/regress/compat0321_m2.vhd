library ieee;
use ieee.std_logic_1164.all;

entity compat0321_m2_ent is
  generic (W : natural := 0);
  port (x : in std_logic_vector(W-1 downto 0);
        z : out std_logic_vector(W-1 downto 0);
        y : out std_logic);
end entity;

architecture rtl of compat0321_m2_ent is
begin
  y <= '1';
end architecture;
