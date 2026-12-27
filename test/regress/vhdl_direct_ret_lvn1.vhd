library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_direct_ret_lvn1 is
end entity;

architecture test of vhdl_direct_ret_lvn1 is
begin
   p_main : process
      variable last_int  : integer := 0;
      variable last_nat  : natural := 0;
      variable last_x01  : X01 := 'X';
      variable last_bool : boolean := false;

      impure function ret_to_int_s(v : signed(15 downto 0)) return integer is
         variable x : integer;
      begin
         x := to_integer(v);
         last_int := x;
         return x;
      end function;

      impure function ret_to_int_u(v : unsigned(15 downto 0)) return natural is
         variable x : natural;
      begin
         x := to_integer(v);
         last_nat := x;
         return x;
      end function;

      impure function ret_to_x01(v : std_ulogic) return X01 is
         variable x : X01;
      begin
         x := to_x01(v);
         last_x01 := x;
         return x;
      end function;

      impure function ret_slv_eq(a, b : std_logic_vector(15 downto 0)) return boolean is
         variable r : boolean;
      begin
         r := (a = b);
         last_bool := r;
         return r;
      end function;

      impure function ret_slv_neq(a, b : std_logic_vector(15 downto 0)) return boolean is
         variable r : boolean;
      begin
         r := (a /= b);
         last_bool := r;
         return r;
      end function;

      impure function ret_num_eq(a, b : unsigned(15 downto 0)) return boolean is
         variable r : boolean;
      begin
         r := (a = b);
         last_bool := r;
         return r;
      end function;

      impure function ret_num_lt(a, b : signed(15 downto 0)) return boolean is
         variable r : boolean;
      begin
         r := (a < b);
         last_bool := r;
         return r;
      end function;

      variable s1, s2 : signed(15 downto 0);
      variable u1, u2 : unsigned(15 downto 0);
      variable v1, v2 : std_logic_vector(15 downto 0);
   begin
      s1 := to_signed(-1234, 16);
      s2 := to_signed(567, 16);
      u1 := to_unsigned(40000, 16);
      u2 := to_unsigned(12345, 16);
      v1 := x"A55A";
      v2 := x"A55A";

      assert ret_to_int_s(s1) = -1234 severity failure;
      assert last_int = -1234 severity failure;
      assert ret_to_int_u(u1) = 40000 severity failure;
      assert last_nat = 40000 severity failure;
      assert ret_to_x01('H') = '1' severity failure;
      assert last_x01 = '1' severity failure;
      assert ret_to_x01('L') = '0' severity failure;
      assert last_x01 = '0' severity failure;
      assert ret_to_x01('Z') = 'X' severity failure;
      assert last_x01 = 'X' severity failure;
      assert ret_slv_eq(v1, v2) severity failure;
      assert last_bool severity failure;
      assert not ret_slv_neq(v1, v2) severity failure;
      assert not last_bool severity failure;
      v2(0) := '1';
      assert ret_slv_neq(v1, v2) severity failure;
      assert last_bool severity failure;
      assert not ret_num_eq(u1, u2) severity failure;
      assert not last_bool severity failure;
      assert ret_num_eq(u1, u1) severity failure;
      assert last_bool severity failure;
      assert ret_num_lt(s1, s2) severity failure;
      assert last_bool severity failure;
      assert not ret_num_lt(s2, s1) severity failure;
      assert not last_bool severity failure;

      wait;
   end process;
end architecture;
