library ieee; use ieee.std_logic_1164.all;
entity mixed_alias5_vh is port (a : inout std_logic_vector(1 downto 0)); end entity;
architecture x of mixed_alias5_vh is
  component io is port (p : inout std_logic_vector(1 downto 0)); end component;
begin
  i: io port map (p => a);
end architecture;
