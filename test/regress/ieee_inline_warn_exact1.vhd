entity ieee_inline_warn_exact1 is
end entity;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

architecture test of ieee_inline_warn_exact1 is
begin
   p_check : process
      variable s1, s2, sr : signed(15 downto 0);
      variable u1, u2, ur : unsigned(15 downto 0);
      variable sw1, sw2   : signed(79 downto 0);
      variable v1, v2     : std_logic_vector(15 downto 0);
      variable n0         : signed(0 downto 1);
      variable x01_v      : X01;
   begin
      -- to_x01 scalar
      assert to_x01(std_ulogic'('0')) = '0' severity failure;
      assert to_x01(std_ulogic'('1')) = '1' severity failure;
      assert to_x01(std_ulogic'('L')) = '0' severity failure;
      assert to_x01(std_ulogic'('H')) = '1' severity failure;
      assert to_x01(std_ulogic'('U')) = 'X' severity failure;
      assert to_x01(std_ulogic'('X')) = 'X' severity failure;
      assert to_x01(std_ulogic'('Z')) = 'X' severity failure;
      assert to_x01(std_ulogic'('W')) = 'X' severity failure;
      assert to_x01(std_ulogic'('-')) = 'X' severity failure;
      x01_v := to_x01(std_ulogic'('H'));
      assert x01_v = '1' severity failure;

      -- std_logic_vector = and /=
      v1 := x"A55A";
      v2 := x"A55A";
      assert v1 = v2 severity failure;
      assert not (v1 /= v2) severity failure;
      v2(0) := '1';
      assert v1 /= v2 severity failure;
      assert not (v1 = v2) severity failure;

      -- signed arithmetic, resize, to_signed, to_integer, comparisons
      s1 := to_signed(-1234, 16);
      s2 := to_signed(567, 16);
      assert to_integer(s1) = -1234 severity failure;
      assert to_integer(s2) = 567 severity failure;
      sr := s1 + s2;
      assert to_integer(sr) = -667 severity failure;
      sr := s1 - s2;
      assert to_integer(sr) = -1801 severity failure;
      assert s1 < s2 severity failure;
      assert s1 <= s2 severity failure;
      assert s2 > s1 severity failure;
      assert s2 >= s1 severity failure;
      assert s1 /= s2 severity failure;
      assert not (s1 = s2) severity failure;
      assert resize(s1, 24) = to_signed(-1234, 24) severity failure;
      assert to_integer(resize(s1, 8)) = -82 severity failure;

      -- unsigned arithmetic, resize, to_unsigned, to_integer, comparisons
      u1 := to_unsigned(40000, 16);
      u2 := to_unsigned(12345, 16);
      assert to_integer(u1) = 40000 severity failure;
      ur := u1 + u2;
      assert to_integer(ur) = 52345 severity failure;
      ur := u1 - u2;
      assert to_integer(ur) = 27655 severity failure;
      assert u1 > u2 severity failure;
      assert u1 >= u2 severity failure;
      assert u2 < u1 severity failure;
      assert u2 <= u1 severity failure;
      assert u1 /= u2 severity failure;
      assert resize(u2, 24) = to_unsigned(12345, 24) severity failure;

      -- metavalue handling (slow path)
      s1 := (others => 'X');
      assert to_integer(s1) = 0 severity failure;
      assert not (s1 = s2) severity failure;
      assert (s1 /= s2) severity failure;
      sr := s1 + s2;
      assert std_logic_vector(sr) = "XXXXXXXXXXXXXXXX" severity failure;

      -- null array handling
      assert to_integer(n0) = 0 severity failure;

      -- wide (>64-bit) signed arithmetic (slow path)
      sw1 := to_signed(-500, 80);
      sw2 := to_signed(125, 80);
      assert (sw1 + sw2) = to_signed(-375, 80) severity failure;
      assert (sw1 - sw2) = to_signed(-625, 80) severity failure;

      wait;
   end process;
end architecture;
