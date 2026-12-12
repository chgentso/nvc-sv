library ieee; use ieee.std_logic_1164.all;
entity mixed_alias4_vh is port (a : inout std_logic; oe : in std_logic); end entity;
architecture x of mixed_alias4_vh is
  component jx is port (P, Q, R : inout std_logic; oe : in std_logic); end component;
  signal s1, s2 : std_logic := 'Z';
begin
  j: jx port map (P => a, Q => s1, R => s2, oe => oe);
  process begin
    wait for 0.5 ns; a <= 'Z'; s1 <= '1';
    wait for 3 ns; assert s2 = '1' report "s2 mismatch" severity failure;
    wait;
  end process;
end architecture;
