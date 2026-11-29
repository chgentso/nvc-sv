-- VHDL testbench of vis_tcl1 (see vis_tcl1.sh)

library ieee;
use ieee.std_logic_1164.all;

entity vis_tcl1 is
end entity;

architecture test of vis_tcl1 is
   component vis_tcl1_vtop is
      port (clk : in std_logic; y : out std_logic_vector(7 downto 0));
   end component;
   signal clk : std_logic := '0';
   signal y   : std_logic_vector(7 downto 0);
begin
   clk <= not clk after 5 ns when now < 200 ns;
   dut: component vis_tcl1_vtop port map (clk, y);
end architecture;
