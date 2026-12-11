-- VHDL top of vhpi42: real, string and array variables, an instance and a
-- generate scope inside a Verilog module instantiated as a component are
-- VHPI objects (vhpi42.sv, vhpi/vhpi42.c)

library ieee;
use ieee.std_logic_1164.all;

entity vhpi42 is
end entity;

architecture test of vhpi42 is
   component vhpi42_v is
      port (clk : in std_logic; d : in std_logic_vector(3 downto 0);
            q : out std_logic_vector(3 downto 0));
   end component;

   signal clk : std_logic := '0';
   signal d   : std_logic_vector(3 downto 0) := X"3";
   signal q   : std_logic_vector(3 downto 0);
begin
   clk <= not clk after 5 ns when now < 100 ns;

   u: component vhpi42_v port map (clk, d, q);
end architecture;
