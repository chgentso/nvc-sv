library ieee;
use ieee.std_logic_1164.all;

entity compat0321_vhpi is
end entity;

architecture test of compat0321_vhpi is
  signal s : string(1 to 2) := "AB";
  signal v : std_logic_vector(7 downto 0) := (others => '0');
begin
end architecture;
