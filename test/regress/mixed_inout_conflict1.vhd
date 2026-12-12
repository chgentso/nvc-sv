library ieee;
use ieee.std_logic_1164.all;

entity mixed_inout_conflict1 is
end entity;

architecture test of mixed_inout_conflict1 is
  component md_conflict is
    port (io : inout std_logic; e1, e2 : in std_logic;
          wio : inout std_logic; we1, we2 : in std_logic);
  end component;

  signal io, wio : std_logic := 'Z';
  signal e1, e2, we1, we2 : std_logic := '0';
begin
  u : md_conflict port map (io => io, e1 => e1, e2 => e2,
                            wio => wio, we1 => we1, we2 => we2);

  process
    procedure check(tag : string; got, exp : std_logic) is
    begin
      assert got = exp
        report tag & ": got=" & std_logic'image(got)
               & " exp=" & std_logic'image(exp)
        severity failure;
    end procedure;
  begin
    io <= 'Z'; wio <= 'Z';
    wait for 1 ns;
    check("init_io", io, 'Z');
    check("init_wio", wio, 'Z');

    e1 <= '1'; we1 <= '1';
    wait for 1 ns;
    check("drv1_io", io, '1');
    check("drv1_wio", wio, 'H');

    -- Both Verilog drivers on (1 vs 0) while VHDL drives 'Z':
    -- strong conflict must be 'X' (not 'U'), weak conflict must be 'W'
    e2 <= '1'; we2 <= '1';
    wait for 1 ns;
    check("conflict_io", io, 'X');
    check("conflict_wio", wio, 'W');

    e1 <= '0'; we1 <= '0';
    wait for 1 ns;
    check("drv0_io", io, '0');
    check("drv0_wio", wio, 'L');

    io <= '1';
    wait for 1 ns;
    check("vhdl_conflict_io", io, 'X');

    e2 <= '0'; we2 <= '0';
    wait for 1 ns;
    check("vhdl_only_io", io, '1');
    check("rel_wio", wio, 'Z');

    report "PASSED";
    wait;
  end process;
end architecture;
