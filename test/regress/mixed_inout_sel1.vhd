library ieee; use ieee.std_logic_1164.all;
entity mixed_inout_sel1 is end entity;
architecture a of mixed_inout_sel1 is
  component vbus is port (d, e : inout std_logic_vector(3 downto 0)); end component;
  signal d, e : std_logic_vector(3 downto 0);
begin
  u: vbus port map (d => d, e => e);
  process begin
    d <= (others => 'Z'); e <= (others => 'Z');
    wait for 1 ns;
    assert d = "ZZLZ" report "undriven: " & to_string(d) severity failure;
    d <= "1111"; e <= "10ZZ";
    wait for 1 ns;
    assert d = "1111" report "driven: " & to_string(d) severity failure;
    assert e = "10ZZ" report "e: " & to_string(e) severity failure;
    d <= "ZZ1Z";
    wait for 1 ns;
    assert d = "ZZ1Z" report "released: " & to_string(d) severity failure;
    report "PASSED";
    wait;
  end process;
end architecture;
