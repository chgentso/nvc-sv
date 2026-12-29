entity r30320_jit_mul_ovf is
end entity;

architecture test of r30320_jit_mul_ovf is
   function mul_check(a : integer; b : integer) return integer is
   begin
      if a = 0 then
         return 0;
      end if;
      return a * b;
   end function;

   function mul_zero(a : integer) return integer is
      variable z : integer := 0;
   begin
      if a /= 0 then
         return a * z;
      end if;
      return 0;
   end function;

   function mul_one(a : integer) return integer is
      variable o : integer := 1;
   begin
      if a = a then
         return a * o;
      end if;
      return 0;
   end function;
begin
   process
      variable s : integer := 0;
   begin
      for i in 1 to 2000 loop
         s := s + mul_zero(i);
         assert mul_zero(i) = 0;
         assert mul_one(i) = i;
         assert mul_check(i, 0) = 0;
         assert mul_check(i, 1) = i;
      end loop;
      assert s = 0;
      wait;
   end process;
end architecture;
