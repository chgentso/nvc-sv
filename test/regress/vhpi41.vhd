-- VHDL top of vhpi41: the nets and variables of a Verilog module
-- instantiated as a component are VHPI signals of type std_ulogic and
-- std_ulogic_vector (vhpi41.sv, vhpi/vhpi41.c)

library ieee;
use ieee.std_logic_1164.all;

entity vhpi41 is
end entity;

architecture test of vhpi41 is
   component vhpi41_v is
      port (d : in std_logic_vector(3 downto 0);
            q : out std_logic_vector(3 downto 0));
   end component;

   signal d : std_logic_vector(3 downto 0) := X"0";
   signal q : std_logic_vector(3 downto 0);
begin
   u: component vhpi41_v port map (d, q);
end architecture;
