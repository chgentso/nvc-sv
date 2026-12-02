library ieee;
use ieee.std_logic_1164.all;

entity psl_sere_single1 is
end entity;

architecture test of psl_sere_single1 is
   signal clk  : std_logic := '0';
   signal a    : std_logic := '0';
   signal b    : std_logic := '1';
   signal c    : std_logic := '0';
   signal done : boolean := false;

   default clock is rising_edge(clk);

   sequence s_single is {a};
begin
   p_clk : process is
   begin
      while not done loop
         clk <= '0';
         wait for 5 ns;
         clk <= '1';
         wait for 5 ns;
      end loop;
      wait;
   end process;

   p_stim : process is
   begin
      -- Set a and c high before the first rising_edge(clk) at 5 ns;
      -- both are '0' at time 0, so an unclocked VHDL assert would fail at 0 ns.
      wait for 2 ns;
      a <= '1';
      c <= '1';

      -- After cycle 0 (5 ns), drop a and c low before cycle 1 (15 ns);
      -- non-always clocked PSL assertions only require cycle 0 to match.
      wait until falling_edge(clk);
      a <= '0';
      c <= '0';

      wait until falling_edge(clk);
      done <= true;
      wait;
   end process;

   -- Clocked PSL single-element SERE assertions (must hold on cycle 0 only)
   p_sere_single : assert {a} report "single SERE failed";
   p_sere_paren  : assert ({a}) report "parenthesized SERE failed";
   p_sere_and    : assert {a} and {c} report "SERE conjunction failed";
   p_sere_seq    : assert s_single report "single sequence instance failed";

   -- Genuine unclocked VHDL concurrent assertion (must remain VHDL assert)
   p_vhdl_conc   : assert b = '1' report "vhdl concurrent assert failed"
      severity failure;
end architecture;
