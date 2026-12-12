library ieee; use ieee.std_logic_1164.all;
entity mixed_alias3 is end entity;
architecture x of mixed_alias3 is
  component jmp is port (A, B : inout std_logic); end component;
  signal a, b : std_logic;
  signal ea, eb : std_logic := '0';
begin
  j: jmp port map (A => a, B => b);
  a <= '1' when ea = '1' else 'Z';
  b <= '0' when eb = '1' else 'Z';
  process begin
    wait for 1 ns;
    assert a = 'Z' and b = 'Z' report "none" severity failure;
    ea <= '1'; wait for 1 ns;
    assert a = '1' and b = '1' report "a=1" severity failure;
    eb <= '1'; wait for 1 ns;
    assert a = 'X' and b = 'X' report "a=1 b=0" severity failure;
    ea <= '0'; wait for 1 ns;
    assert a = '0' and b = '0' report "b=0" severity failure;
    report "PASSED";
    wait;
  end process;
end architecture;
