library ieee;
use ieee.std_logic_1164.all;

entity mixed_weak_strength_vhdl is
  port (
    i_h   : in  std_logic;
    i_l   : in  std_logic;
    i_w   : in  std_logic;
    o_h   : out std_logic;
    o_l   : out std_logic;
    o_w   : out std_logic;
    o_vec : out std_logic_vector(2 downto 0)
  );
end entity;

architecture a of mixed_weak_strength_vhdl is
begin
  o_h   <= 'H';
  o_l   <= 'L';
  o_w   <= 'W';
  o_vec <= "HLW";

  process begin
    wait for 500 ps;
    assert i_h = 'H' report "FAIL i_h=" & std_logic'image(i_h) severity failure;
    assert i_l = 'L' report "FAIL i_l=" & std_logic'image(i_l) severity failure;
    assert i_w = 'W' report "FAIL i_w=" & std_logic'image(i_w) severity failure;
    report "VHDL_CHILD_PASSED";
    wait;
  end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity mixed_weak_strength is
end entity;

architecture a of mixed_weak_strength is
  component mixed_weak_strength_mid is
    port (
      p_h    : inout std_logic;
      p_l    : inout std_logic;
      p_w    : inout std_logic;
      sv_out : out   std_logic_vector(2 downto 0)
    );
  end component;

  signal s_h, s_l, s_w : std_logic := 'Z';
  signal sv_out        : std_logic_vector(2 downto 0);
begin
  u: mixed_weak_strength_mid port map (
    p_h    => s_h,
    p_l    => s_l,
    p_w    => s_w,
    sv_out => sv_out
  );

  process begin
    wait for 500 ps;
    assert s_h = 'H' report "FAIL s_h=" & std_logic'image(s_h) severity failure;
    assert s_l = 'L' report "FAIL s_l=" & std_logic'image(s_l) severity failure;
    assert s_w = 'W' report "FAIL s_w=" & std_logic'image(s_w) severity failure;
    assert sv_out = "HLW" report "FAIL sv_out" severity failure;
    report "PASSED";
    wait;
  end process;
end architecture;
