library ieee;
use ieee.std_logic_1164.all;

entity psl_fast2_dut is
   port (
      clk : in std_logic;
      a   : in std_logic;
      b   : in std_logic;
      c   : in std_logic
   );
end entity;

architecture rtl of psl_fast2_dut is
   signal a_q : std_logic := '0';
   default clock is rising_edge(clk);
begin
   p_ff : process (clk) is
   begin
      if rising_edge(clk) then
         a_q <= a;
      end if;
   end process;

   -- 1. Cover with report message + functional coverage counter
   cov_ab : cover {a = '1'; b = '1'} report "cov_ab_hit";

   -- 2. Failing assertion with default message (source snippet)
   fail_def : assert always (a_q = '1' -> b = '1');

   -- 3. Failing assertion with custom message (Label trace)
   fail_msg : assert always (a = '1' -> c = '1') report "custom_a_implies_c_failed";

   -- 4. Failing assumption (Label trace)
   fail_asm : assume always (not (a = '1' and b = '0' and c = '0'));

   -- 5. Strong liveness property unsatisfied at end of simulation
   live_fail : assert always (a = '1' -> eventually! (b = '1' and c = '1'));
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_island_psl_fast2 is
end entity;

architecture tb of vhdl_island_psl_fast2 is
   signal clk  : std_logic := '0';
   signal a    : std_logic := '0';
   signal b    : std_logic := '0';
   signal c    : std_logic := '0';
   signal done : boolean := false;
begin
   dut : entity work.psl_fast2_dut
      port map (clk => clk, a => a, b => b, c => c);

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
      -- Cycle 0: idle
      wait until falling_edge(clk);
      -- Cycle 1: a=1, b=0, c=0 -> fail_msg, fail_asm, arms live_fail & cov_ab
      a <= '1'; b <= '0'; c <= '0';
      wait until falling_edge(clk);
      -- Cycle 2: a=0, b=1, c=0 -> cov_ab hits, a_q=1 & b=1 passes fail_def
      a <= '0'; b <= '1'; c <= '0';
      wait until falling_edge(clk);
      -- Cycle 3: a=1, b=0, c=1 -> arms a_q & cov_ab
      a <= '1'; b <= '0'; c <= '1';
      wait until falling_edge(clk);
      -- Cycle 4: a=0, b=0, c=0 -> fail_def fails (a_q=1, b=0)
      a <= '0'; b <= '0'; c <= '0';
      wait until falling_edge(clk);
      -- Cycle 5: a=1, b=1, c=0
      a <= '1'; b <= '1'; c <= '0';
      wait until falling_edge(clk);
      -- Cycle 6: a=0, b=1, c=0 -> second cov_ab hit
      a <= '0'; b <= '1'; c <= '0';
      wait until falling_edge(clk);
      done <= true;
      wait;
   end process;
end architecture;
