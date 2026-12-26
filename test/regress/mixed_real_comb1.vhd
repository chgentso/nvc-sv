entity mixed_real_comb1 is
end entity;

architecture sim of mixed_real_comb1 is
  component mixed_real_comb1_sub is
    port (
      a    : in  real := 0.0;
      y_ac : out real := 0.0;
      y_as : out real := 0.0
    );
  end component;

  signal a    : real := 4.0;
  signal y_ac : real := 0.0;
  signal y_as : real := 0.0;
begin
  u : mixed_real_comb1_sub
    port map (a => a, y_ac => y_ac, y_as => y_as);

  process
  begin
    wait for 10 ps;
    assert y_ac = -3.5 report "FAIL t0 y_ac=" & real'image(y_ac) severity failure;
    assert y_as = -3.5 report "FAIL t0 y_as=" & real'image(y_as) severity failure;

    a <= -2.5;
    wait for 10 ps;
    assert y_ac = 3.0 report "FAIL t1 y_ac=" & real'image(y_ac) severity failure;
    assert y_as = 3.0 report "FAIL t1 y_as=" & real'image(y_as) severity failure;

    report "MIXED_REAL_COMB_PASSED";
    wait;
  end process;
end architecture;
