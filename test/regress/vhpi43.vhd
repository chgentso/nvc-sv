-- VHDL levels of vhpi43: the top level (1) instantiates a Verilog module
-- (2) which instantiates the entity vhpi43_e2 (3), which instantiates a
-- Verilog module (4) as a component (vhpi43.sv, vhpi/vhpi43.c)

library ieee;
use ieee.std_logic_1164.all;

entity vhpi43_e2 is
   port (x : in std_logic_vector(3 downto 0);
         z : out std_logic_vector(3 downto 0));
end entity;

architecture rtl of vhpi43_e2 is
   component vhpi43_v3 is
      port (b : in std_logic_vector(3 downto 0);
            c : out std_logic_vector(3 downto 0));
   end component;

   signal e2s : std_logic_vector(3 downto 0);
   signal e2i : integer := 42;
begin
   e2s <= x xor "1010";
   u3: component vhpi43_v3 port map (e2s, z);
end architecture;

-------------------------------------------------------------------------------

library ieee;
use ieee.std_logic_1164.all;

entity vhpi43 is
end entity;

architecture test of vhpi43 is
   component vhpi43_v1 is
      port (a : in std_logic_vector(3 downto 0);
            y : out std_logic_vector(3 downto 0));
   end component;

   signal a : std_logic_vector(3 downto 0) := X"0";
   signal y : std_logic_vector(3 downto 0);
begin
   u1: component vhpi43_v1 port map (a, y);

   process is
   begin
      wait for 10 ns;
      a <= X"5";
      wait for 10 ns;
      a <= X"C";
      wait;
   end process;

   process (y) is
   begin
      report "level 1 y=" & to_hstring(y);
   end process;
end architecture;
