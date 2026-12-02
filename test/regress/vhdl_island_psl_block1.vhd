library ieee;
use ieee.std_logic_1164.all;

entity vhdl_island_psl_block1 is
end entity;

architecture test of vhdl_island_psl_block1 is
   signal clk  : std_logic := '0';
   signal a    : std_logic := '0';
   signal d_in : std_logic_vector(3 downto 0) := x"0";
   signal done : boolean := false;

   default clock is rising_edge(clk);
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
      wait until falling_edge(clk);
      a    <= '1';
      d_in <= x"5";
      wait until falling_edge(clk);
      a    <= '0';
      d_in <= x"a";
      wait until falling_edge(clk);
      a    <= '1';
      d_in <= x"3";
      wait until falling_edge(clk);
      a    <= '0';
      d_in <= x"0";
      wait until falling_edge(clk);
      wait until falling_edge(clk);
      done <= true;
      wait;
   end process;

   -- Case 1: Inlined block with local FF signals read only by PSL directives
   b_psl : block is
      signal a_prev : std_logic := '0';
      signal d_prev : std_logic_vector(3 downto 0) := x"0";
   begin
      p_ff : process (clk) is
      begin
         if rising_edge(clk) then
            a_prev <= a;
            d_prev <= d_in;
         end if;
      end process;

      p_a_prev : assert always (a = '1' -> next (a_prev = '1'));
      p_d_prev : assert always (d_in = x"5" -> next (d_prev = x"5"));
   end block;

   -- Case 2: Inlined block with local FF signal read only by an unfused process
   b_unfused : block is
      signal u_reg : std_logic_vector(3 downto 0) := x"0";
   begin
      p_ff : process (clk) is
      begin
         if rising_edge(clk) then
            u_reg <= d_in;
         end if;
      end process;

      p_chk : process is
         variable seen_5 : boolean := false;
         variable seen_a : boolean := false;
      begin
         while not done loop
            wait until rising_edge(clk);
            wait for 1 ns;
            if u_reg = x"5" then
               seen_5 := true;
            elsif u_reg = x"a" then
               seen_a := true;
            end if;
         end loop;
         assert seen_5 report "b_unfused never observed u_reg = x5" severity failure;
         assert seen_a report "b_unfused never observed u_reg = xa" severity failure;
         wait;
      end process;
   end block;

   -- Case 3: Nested block inside if-generate with both PSL and unfused readers
   g_en : if true generate
      signal gen_q : std_logic := '0';
   begin
      p_gen : process (clk) is
      begin
         if rising_edge(clk) then
            gen_q <= a;
         end if;
      end process;

      b_nested : block is
         signal nested_q : std_logic := '0';
      begin
         p_nested : process (clk) is
         begin
            if rising_edge(clk) then
               nested_q <= gen_q;
            end if;
         end process;

         p_nested_psl : assert always (a = '1' -> next[2] (nested_q = '1'));

         p_nested_chk : process is
            variable seen_gen    : boolean := false;
            variable seen_nested : boolean := false;
         begin
            while not done loop
               wait until rising_edge(clk);
               wait for 1 ns;
               if gen_q = '1' then
                  seen_gen := true;
               end if;
               if nested_q = '1' then
                  seen_nested := true;
               end if;
            end loop;
            assert seen_gen report "g_en never observed gen_q = '1'" severity failure;
            assert seen_nested report "b_nested never observed nested_q = '1'" severity failure;
            wait;
         end process;
      end block;
   end generate;

   -- Case 4: Single-iteration for-generate with nested block
   g_for1 : for i in 0 to 0 generate
      signal for_q : std_logic := '0';
   begin
      p_for1 : process (clk) is
      begin
         if rising_edge(clk) then
            for_q <= a;
         end if;
      end process;

      p_for1_psl : assert always (a = '1' -> next (for_q = '1'));
   end generate;

   -- Case 5: Multi-iteration for-generate with nested block
   g_lanes : for i in 0 to 1 generate
      signal lane_q : std_logic := '0';
   begin
      p_lane : process (clk) is
      begin
         if rising_edge(clk) then
            lane_q <= a;
         end if;
      end process;

      b_inner : block is
         signal inner_q : std_logic := '0';
      begin
         p_inner : process (clk) is
         begin
            if rising_edge(clk) then
               inner_q <= lane_q;
            end if;
         end process;

         p_inner_psl : assert always (a = '1' -> next[2] (inner_q = '1'));

         p_inner_chk : process is
            variable seen_lane  : boolean := false;
            variable seen_inner : boolean := false;
         begin
            while not done loop
               wait until rising_edge(clk);
               wait for 1 ns;
               if lane_q = '1' then
                  seen_lane := true;
               end if;
               if inner_q = '1' then
                  seen_inner := true;
               end if;
            end loop;
            assert seen_lane report "g_lanes never observed lane_q = '1'" severity failure;
            assert seen_inner report "b_inner never observed inner_q = '1'" severity failure;
            wait;
         end process;
      end block;
   end generate;
end architecture;
