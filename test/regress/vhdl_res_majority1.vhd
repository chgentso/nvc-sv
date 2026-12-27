entity vhdl_res_majority1 is
end entity;

architecture test of vhdl_res_majority1 is
   type bit_vec is array (natural range <>) of bit;

   -- Non-foldable 3-driver majority voter on bit with tie-break to '0'.
   -- Its 2-driver table equals AND (which IS associative!), so R_ASSOC
   -- would wrongly resolve ('0', '1', '1') to '0' instead of '1'.
   function maj3(v : bit_vec) return bit is
      variable ones  : integer := 0;
      variable zeros : integer := 0;
   begin
      for i in v'range loop
         if v(i) = '1' then
            ones := ones + 1;
         else
            zeros := zeros + 1;
         end if;
      end loop;
      if ones > zeros then
         return '1';
      else
         return '0';
      end if;
   end function;

   subtype maj_bit is maj3 bit;
   signal bus_maj : maj_bit := '0';
   signal d0, d1, d2 : bit := '0';

   -- Also test a 4-literal slice of a 20-literal enum with resolution
   type big_e is (E0, E1, E2, E3, E4, E5, E6, E7, E8, E9,
                  E10, E11, E12, E13, E14, E15, E16, E17, E18, E19);
   type big_e_vec is array (natural range <>) of big_e;

   function pick_max(v : big_e_vec) return big_e is
      variable r : big_e := E0;
   begin
      for i in v'range loop
         if v(i) > r then
            r := v(i);
         end if;
      end loop;
      return r;
   end function;

   subtype hi_e is pick_max big_e range E16 to E19;
   signal s_hi : hi_e := E16;
   signal h0 : hi_e := E17;
   signal h1 : hi_e := E19;
begin
   bus_maj <= d0;
   bus_maj <= d1;
   bus_maj <= d2;

   s_hi <= h0;
   s_hi <= h1;

   p_check : process
   begin
      d0 <= '0'; d1 <= '1'; d2 <= '1';
      wait for 10 ns;
      assert bus_maj = '1'
         report "maj3('0','1','1') got " & bit'image(bus_maj) & " expected '1'"
         severity failure;
      assert s_hi = E19
         report "hi_e pick_max(E17,E19) got " & big_e'image(s_hi) & " expected E19"
         severity failure;

      d0 <= '0'; d1 <= '0'; d2 <= '1';
      h0 <= E18; h1 <= E16;
      wait for 10 ns;
      assert bus_maj = '0'
         report "maj3('0','0','1') got " & bit'image(bus_maj) & " expected '0'"
         severity failure;
      assert s_hi = E18
         report "hi_e pick_max(E18,E16) got " & big_e'image(s_hi) & " expected E18"
         severity failure;

      wait;
   end process;
end architecture;
