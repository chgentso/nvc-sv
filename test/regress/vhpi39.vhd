-- VHDL top of vhpi39: the ports of a Verilog module instantiated as a
-- component are seen through VHPI with the types of the component and the
-- values put there reach the Verilog module (vhpi39.sv, vhpi/vhpi39.c)

library ieee;
use ieee.std_logic_1164.all;

entity vhpi39 is
end entity;

architecture test of vhpi39 is
   component vhpi39_v is
      port (a : in std_logic; b : in std_logic_vector(7 downto 0);
            y : out std_logic; z : out std_logic_vector(7 downto 0));
   end component;

   signal a : std_logic := '0';
   signal b : std_logic_vector(7 downto 0) := X"00";
   signal y : std_logic;
   signal z : std_logic_vector(7 downto 0);
begin
   u: component vhpi39_v port map (a, b, y, z);

   process (y, z) is
   begin
      report "vhdl y=" & std_logic'image(y) & " z=" & to_hstring(z);
   end process;
end architecture;
