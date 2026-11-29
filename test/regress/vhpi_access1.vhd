-- VHDL testbench of vhpi_access1: a Verilog module whose hidden nets a
-- VHPI tool looks up by name (vhpi/vhpi_access1.c)

library ieee;
use ieee.std_logic_1164.all;

entity vhpi_access1 is
end entity;

architecture test of vhpi_access1 is
   component vhpi_access1_vtop is
      port (clk : in std_logic; y : out std_logic_vector(7 downto 0));
   end component;
   signal clk : std_logic := '0';
   signal y   : std_logic_vector(7 downto 0);
begin
   clk <= not clk after 5 ns when now < 100 ns;
   dut: component vhpi_access1_vtop port map (clk, y);
end architecture;
