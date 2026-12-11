library ieee;
use ieee.std_logic_1164.all;

entity mixed68 is
end entity;

architecture test of mixed68 is
  component mixed68_cell is
    port (y : out std_logic; a : in std_logic);
  end component;
  signal a, y1, y2 : std_logic := '0';
begin
  u1: component mixed68_cell port map (y => y1, a => a);
  u2: component mixed68_cell port map (y => y2, a => a);

  process
  begin
    wait for 5 ns;
    a <= '1';
    wait for 1 ns;
    report "y1=" & std_logic'image(y1) & " y2=" & std_logic'image(y2);
    wait;
  end process;
end architecture;
