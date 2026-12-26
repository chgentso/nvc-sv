entity cover_lcov1 is
end entity;

architecture test of cover_lcov1 is
begin
   p1: process is
      variable a, b : integer := 0;
   begin
      a := 1; b := 0;
      if a = 1 then
         b := 10;
      else
         b := 20;
      end if;
      assert b = 10;
      wait;
   end process;
end architecture;
