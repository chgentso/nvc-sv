library ieee;
use ieee.std_logic_1164.all;

entity mixed_input_logic is
end entity;

architecture a of mixed_input_logic is
  component mixed_input_logic_c is
    port (
      a  : in std_logic;
      b  : in std_logic;
      c  : in std_logic;
      d  : in std_logic;
      e  : in std_logic;
      v  : in std_logic_vector(1 downto 0);
      w  : in std_logic_vector(1 downto 0);
      wx : inout std_logic;
      sx : inout std_logic
    );
  end component;

  signal sh : std_logic := 'H';
  signal vh : std_logic_vector(1 downto 0) := "HL";
  signal vl : std_logic_vector(1 downto 0) := "LH";
  signal wx : std_logic := 'Z';
  signal sx : std_logic := 'Z';
begin
  u: mixed_input_logic_c
    port map (a => sh, b => sh, c => sh, d => sh, e => sh,
              v => vh, w => vl, wx => wx, sx => sx);

  process
  begin
    wait for 10 ps;
    assert wx = 'W' report "FAIL wx=" & std_logic'image(wx) severity failure;
    assert sx = 'X' report "FAIL sx=" & std_logic'image(sx) severity failure;
    report "VHDL_X_PASSED";
    wait;
  end process;
end architecture;
