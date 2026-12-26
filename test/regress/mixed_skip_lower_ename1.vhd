library ieee;
use ieee.std_logic_1164.all;

entity ename_vhdl_mon is
end entity;

architecture test of ename_vhdl_mon is
begin
  process is
    alias p is << constant .mixed_skip_lower_ename1.u_leaf.P : integer >>;
    alias s is << signal .mixed_skip_lower_ename1.u_leaf.y : std_logic >>;
  begin
    wait for 1 ns;
    assert p = 9 report "expected P=9 got " & integer'image(p) severity failure;
    assert s = '1' report "expected y='1'" severity failure;
    report "MIXED_SKIP_LOWER_ENAME_PASSED";
    wait;
  end process;
end architecture;
