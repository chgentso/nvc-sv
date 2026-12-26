entity vhdl_trig_res_fast1 is
end entity;

library ieee;
use ieee.std_logic_1164.all;

architecture test of vhdl_trig_res_fast1 is
   signal clk     : std_logic := 'U';
   signal bus1    : std_logic := 'Z';
   signal bus2    : std_logic := 'Z';
   signal bus3    : std_logic := 'Z';
   signal vec3    : std_logic_vector(7 downto 0) := (others => 'Z');
   signal rises   : integer := 0;
   signal falls   : integer := 0;
   signal done    : boolean := false;
begin
   -- 3-driver resolved scalar and vector
   bus3 <= 'Z' when not done else 'Z';
   bus3 <= 'L';
   bus3 <= '1' when rises >= 2 else 'Z';

   vec3 <= x"ZZ";
   vec3 <= "LLLLHHHH";
   vec3 <= x"A5" when rises >= 2 else (others => 'Z');

   -- 2-driver resolved scalar
   bus2 <= 'H';
   bus2 <= '0' when rises >= 1 else 'Z';

   p_rise : process
   begin
      wait until rising_edge(clk);
      rises <= rises + 1;
   end process;

   p_fall : process
   begin
      wait until falling_edge(clk);
      falls <= falls + 1;
   end process;

   p_stim : process
   begin
      -- U -> 1 is NOT a rising edge per IEEE 1164
      clk <= '1';
      wait for 5 ns;
      assert rises = 0 and falls = 0 report "U->1 should not trigger rising_edge" severity failure;

      -- 1 -> 0 IS a falling edge
      clk <= '0';
      wait for 5 ns;
      assert rises = 0 and falls = 1 report "1->0 should trigger falling_edge" severity failure;

      -- 0 -> L is NOT a rising edge
      clk <= 'L';
      wait for 5 ns;
      assert rises = 0 and falls = 1 report "0->L should not trigger rising_edge" severity failure;

      -- L -> 1 IS a rising edge (To_X01('L')='0', To_X01('1')='1')
      clk <= '1';
      wait for 5 ns;
      assert rises = 1 and falls = 1 report "L->1 should trigger rising_edge" severity failure;
      assert bus2 = '0' report "2-driver H+0 should resolve to 0" severity failure;
      assert bus3 = 'L' report "3-driver Z+L+Z should resolve to L" severity failure;
      assert vec3 = "LLLLHHHH" report "3-driver vec should resolve to LLLLHHHH" severity failure;

      -- 1 -> X is NOT a falling edge
      clk <= 'X';
      wait for 5 ns;
      assert rises = 1 and falls = 1 report "1->X should not trigger falling_edge" severity failure;

      -- X -> 0 -> 1 -> H -> 0
      clk <= '0';
      wait for 5 ns;
      assert rises = 1 and falls = 1 report "X->0 should not trigger falling_edge" severity failure;

      clk <= 'H';
      wait for 5 ns;
      assert rises = 2 and falls = 1 report "0->H should trigger rising_edge" severity failure;
      assert bus3 = '1' report "3-driver Z+L+1 should resolve to 1" severity failure;
      assert vec3 = x"A5" report "3-driver vec should resolve to A5" severity failure;

      clk <= '0';
      wait for 5 ns;
      assert rises = 2 and falls = 2 report "H->0 should trigger falling_edge" severity failure;

      -- Exercise pure wait for 0 ns delta chains
      for i in 1 to 20 loop
         wait for 0 ns;
      end loop;

      done <= true;
      wait;
   end process;
end architecture;
