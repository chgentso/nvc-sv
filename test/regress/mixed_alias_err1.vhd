library ieee; use ieee.std_logic_1164.all;
entity vh is port (a, b : inout std_logic); end entity;
architecture x of vh is
  component jmp is port (A, B : inout std_logic); end component;
begin
  j: jmp port map (A => a, B => b);
end architecture;
