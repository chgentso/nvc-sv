library ieee;
use ieee.std_logic_1164.all;

entity psl_fast3_dut is
   port (
      clk : in  std_logic;
      a   : in  std_logic;
      b   : in  std_logic;
      c   : in  std_logic;
      x_i : in  std_logic;
      q_o : out std_logic
   );
end entity;

architecture rtl of psl_fast3_dut is
   signal r_a : std_logic := '0';
   signal r_b : std_logic := '0';
   signal r_x : std_logic := '0';

   default clock is rising_edge(clk);
begin
   p_ff : process (clk) is
   begin
      if rising_edge(clk) then
         r_a <= a;
         r_b <= b;
         r_x <= x_i;
      end if;
   end process;

   q_o <= r_a xor r_b xor r_x;

   -- Multi-cycle SERE active across Mode A -> Mode B deopt when x_i='X'
   p_seq_ok   : assert always ({a = '1'} |=> {b = '1'; c = '1'});
   -- Multi-cycle SERE that fails right on/after deopt cycle
   p_seq_fail : assert always ({a = '1'} |=> {b = '1'; r_x = '1'})
                   report "seq_fail_across_deopt";
   -- prev() shift register must remain intact across Mode A -> Mode B deopt
   p_prev_ok  : assert always (c = '1' -> prev(a, 2) = '1');
   p_cov_deopt : cover {a = '1'; b = '1'; c = '1'} report "cov_across_deopt";
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_island_psl_fast3 is
end entity;

architecture tb of vhdl_island_psl_fast3 is
   signal clk  : std_logic := '0';
   signal a    : std_logic := '0';
   signal b    : std_logic := '0';
   signal c    : std_logic := '0';
   signal x_i  : std_logic := '0';
   signal q_o  : std_logic;
   signal done : boolean := false;
begin
   dut : entity work.psl_fast3_dut
      port map (clk => clk, a => a, b => b, c => c, x_i => x_i, q_o => q_o);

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
      -- Phase 1: Clean 2-state cycles (runs in Mode A under SPEC_FORCE=A)
      wait until falling_edge(clk);
      a <= '1'; b <= '0'; c <= '0'; x_i <= '1';
      wait until falling_edge(clk);
      -- Cycle 2: mid-sequence {a} |=> {b; c}, still clean 2-state
      a <= '0'; b <= '1'; c <= '0'; x_i <= '1';
      wait until falling_edge(clk);
      -- Cycle 3: completes first sequence cleanly in Mode A
      a <= '0'; b <= '0'; c <= '1'; x_i <= '1';
      wait until falling_edge(clk);
      -- Phase 2: Start second sequence in Mode A, then inject 'X' mid-sequence!
      a <= '1'; b <= '0'; c <= '0'; x_i <= '0';
      wait until falling_edge(clk);
      -- Cycle 5: b='1' AND x_i='X' -> triggers Mode A -> Mode B deopt mid-SERE!
      a <= '0'; b <= '1'; c <= '0'; x_i <= 'X';
      wait until falling_edge(clk);
      -- Cycle 6: c='1', r_x='X' -> p_seq_ok & p_prev_ok & p_cov_deopt succeed,
      --          p_seq_fail fails cleanly in Mode B (no lost failure!)
      a <= '0'; b <= '0'; c <= '1'; x_i <= '0';
      wait until falling_edge(clk);
      -- Cycle 7: return to 2-state and trigger another sequence that fails p_seq_ok
      a <= '1'; b <= '0'; c <= '0'; x_i <= '1';
      wait until falling_edge(clk);
      a <= '0'; b <= '1'; c <= '0'; x_i <= '1';
      wait until falling_edge(clk);
      a <= '0'; b <= '0'; c <= '0'; x_i <= '1';
      wait until falling_edge(clk);
      done <= true;
      wait;
   end process;
end architecture;
