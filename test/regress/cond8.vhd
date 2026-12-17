-- VHDL-2019 parenthesised conditional expression as a delay

entity cond8 is end entity;
architecture test of cond8 is
  signal clk : bit;
  signal sel : boolean := true;
  signal x : integer := 0;
begin
  clk <= '1' after (5 ns when sel else 7 ns);
  process
  begin
    x <= 1 after (2 ns when not sel else 3 ns);
    wait for 4 ns;
    assert x = 1;
    assert clk = '0';
    wait for 2 ns;
    assert clk = '1';
    report "done";
    wait;
  end process;
end architecture;
