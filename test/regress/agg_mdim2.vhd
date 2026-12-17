-- Aggregate of a multidimensional array subtype with an index constraint
-- and an unconstrained element type: the index ranges come from the
-- subtype (LRM 08 section 5.3.2.2)

entity agg_mdim2 is end entity;
architecture test of agg_mdim2 is
  type ma_t is array (1 downto 0, 7 downto 0) of bit_vector;
  constant c : ma_t := (others => (others => "0101"));
  signal s : ma_t(open)(1 to 2);
begin
  process
  begin
    assert c(1, 7) = "0101";
    assert c'length(2) = 8;
    s <= (others => (others => "10"));
    wait for 1 ns;
    assert s(0, 0) = "10";
    report "done";
    wait;
  end process;
end architecture;
