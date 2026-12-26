library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mixed_extcase1_vhdl is
  port (
    \In\  : in  signed(4 downto 0);
    \in\  : in  bit;
    y_i   : out integer;
    y_b   : out bit
  );
end entity;

architecture rtl of mixed_extcase1_vhdl is
begin
  y_i <= to_integer(\In\) + 1;
  y_b <= not \in\;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity mixed_extcase1 is
end entity;

architecture sim of mixed_extcase1 is
  component mixed_extcase1_vhdl is
    port (
      \In\ : in  signed(4 downto 0);
      \in\ : in  bit;
      y_i  : out integer;
      y_b  : out bit
    );
  end component;

  component mixed_extcase1_sv is
    port (
      \In\  : out integer;
      pr3   : out bit_vector(2 downto 0);
      \abs\ : in  signed(4 downto 0);
      \in\  : out std_logic
    );
  end component;

  signal s_in5 : signed(4 downto 0) := to_signed(-3, 5);
  signal s_bit : bit := '1';
  signal v_yi  : integer := 0;
  signal v_yb  : bit := '1';
  signal sv_in_hi : integer := 0;
  signal sv_p3    : bit_vector(2 downto 0) := "000";
  signal sv_in_lo : std_logic := '0';
begin
  u_v : mixed_extcase1_vhdl
    port map (\In\ => s_in5, \in\ => s_bit, y_i => v_yi, y_b => v_yb);

  u_sv : mixed_extcase1_sv
    port map (\In\ => sv_in_hi, pr3 => sv_p3, \abs\ => s_in5, \in\ => sv_in_lo);

  process
  begin
    wait for 10 ps;
    assert v_yi = -2 report "FAIL v_yi=" & integer'image(v_yi) severity failure;
    assert v_yb = '0' report "FAIL v_yb" severity failure;
    assert sv_in_hi = 7 report "FAIL sv_in_hi=" & integer'image(sv_in_hi) severity failure;
    assert sv_p3 = "101" report "FAIL sv_p3" severity failure;
    assert sv_in_lo = '1' report "FAIL sv_in_lo" severity failure;

    s_in5 <= to_signed(6, 5);
    s_bit <= '0';
    wait for 10 ps;
    assert v_yi = 7 report "FAIL v_yi2=" & integer'image(v_yi) severity failure;
    assert v_yb = '1' report "FAIL v_yb2" severity failure;
    assert sv_in_hi = 16 report "FAIL sv_in_hi2=" & integer'image(sv_in_hi) severity failure;
    assert sv_p3 = "110" report "FAIL sv_p32" severity failure;
    assert sv_in_lo = '0' report "FAIL sv_in_lo2" severity failure;

    report "MIXED_EXTCASE_PASSED";
    wait;
  end process;
end architecture;
