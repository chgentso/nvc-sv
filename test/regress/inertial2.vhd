-- Check that inertial pulse rejection on a signal smaller than 8 bytes
-- compares only the signal's own bytes, not trailing bytes read past
-- the source slice or left behind after a nexus split.

entity inertial2 is
end entity;

architecture test of inertial2 is
  signal src    : bit_vector(0 to 7) := "11000000";
  signal dst    : bit_vector(0 to 1) := "00";
  signal splitv : bit_vector(0 to 3) := "0000";
  signal seen   : boolean := false;
begin
  -- Trigger a nexus split of splitv so its lower half shrinks from 4 to 2 bytes
  process is
  begin
    splitv(2 to 3) <= "11" after 1 ns;
    wait;
  end process;

  process is
  begin
    -- Drive dst with "11" at 20 ns while trailing src(2 to 7) = "000000"
    dst <= reject 20 ns inertial src(0 to 1) after 20 ns;
    wait for 10 ns;

    -- Queue an intermediate differing value at 30 ns with transport delay
    -- so the 20 ns transaction survives, and change src(2 to 7)
    src <= "11111111";
    dst <= transport "00" after 20 ns;
    wait for 5 ns;

    -- Now at 15 ns schedule "11" at 40 ns with reject 25 ns (window [15, 40)).
    -- The 30 ns "00" transaction is rejected, while the 20 ns "11" transaction
    -- matches the new value and must survive.
    dst <= reject 25 ns inertial src(0 to 1) after 25 ns;
    wait for 5 ns;

    -- At 20 ns, dst must already be "11"
    wait for 1 ps;
    assert dst = "11"
      report "expected dst = 11 at 20 ns, got " & to_string(dst)
      severity failure;
    seen <= true;

    -- Same check on the lower half of a split nexus
    splitv(0 to 1) <= reject 20 ns inertial "11" after 20 ns;
    wait for 10 ns;
    splitv(0 to 1) <= transport "00" after 20 ns;
    wait for 5 ns;
    splitv(0 to 1) <= reject 25 ns inertial "11" after 25 ns;
    wait for 5 ns;
    wait for 1 ps;
    assert splitv(0 to 1) = "11"
      report "expected splitv(0 to 1) = 11 at 40 ns, got "
             & to_string(splitv(0 to 1))
      severity failure;

    wait for 30 ns;
    assert seen severity failure;
    report "PASSED";
    wait;
  end process;
end architecture;
