entity vhdl_postponed_fail1 is
end entity;

architecture test of vhdl_postponed_fail1 is
   signal s : integer := 0;
begin
   p_stim : process
   begin
      s <= 1;
      wait for 10 ns;
      wait;
   end process;

   p_post : postponed process
   begin
      wait for 10 ns;
      report "postponed before fail" severity note;
      report "postponed fail" severity failure;
      wait;
   end process;

   p_post2 : postponed process
   begin
      wait for 10 ns;
      report "postponed second ran" severity note;
      wait;
   end process;
end architecture;
