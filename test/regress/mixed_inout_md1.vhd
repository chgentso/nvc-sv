library ieee;
use ieee.std_logic_1164.all;

entity mixed_inout_md1 is
end entity;

architecture test of mixed_inout_md1 is
  component md_pulldown is
    port (io : inout std_logic; e1 : in std_logic);
  end component;
  component md_pullup is
    port (io : inout std_logic; e1 : in std_logic);
  end component;
  component md_two_drv is
    port (io : inout std_logic; e1, e2 : in std_logic);
  end component;

  signal pd_io, pu_io, td_io : std_logic := 'Z';
  signal pd_e1, pu_e1, td_e1, td_e2 : std_logic := '0';
begin
  u_pd : md_pulldown port map (io => pd_io, e1 => pd_e1);
  u_pu : md_pullup   port map (io => pu_io, e1 => pu_e1);
  u_td : md_two_drv  port map (io => td_io, e1 => td_e1, e2 => td_e2);

  process
    procedure check(tag : string; got, exp : std_logic) is
    begin
      assert got = exp
        report tag & ": got=" & std_logic'image(got)
               & " exp=" & std_logic'image(exp)
        severity failure;
    end procedure;
  begin
    pd_io <= 'Z'; pu_io <= 'Z'; td_io <= 'Z';
    wait for 1 ns;
    check("pd_idle", pd_io, 'L');
    check("pu_idle", pu_io, 'H');
    check("td_idle", td_io, 'Z');

    -- Drive from Verilog
    pd_e1 <= '1'; pu_e1 <= '1'; td_e1 <= '1';
    wait for 1 ns;
    check("pd_v1", pd_io, '1');
    check("pu_v0", pu_io, '0');
    check("td_v1", td_io, '1');

    -- Release Verilog -> back to pull / Z immediately (not 1 update late)
    pd_e1 <= '0'; pu_e1 <= '0'; td_e1 <= '0';
    wait for 1 ns;
    check("pd_rel", pd_io, 'L');
    check("pu_rel", pu_io, 'H');
    check("td_rel", td_io, 'Z');

    -- Second Verilog driver on td
    td_e2 <= '1';
    wait for 1 ns;
    check("td_v0", td_io, '0');

    -- VHDL drives against pull / against Verilog driver
    pd_io <= '1'; pu_io <= '0'; td_io <= '1';
    wait for 1 ns;
    check("pd_vhdl1", pd_io, '1');
    check("pu_vhdl0", pu_io, '0');
    check("td_conflict", td_io, 'X');

    -- Release Verilog driver while VHDL holds '1'
    td_e2 <= '0';
    wait for 1 ns;
    check("td_vhdl1", td_io, '1');

    -- Release VHDL -> back to pull / Z
    pd_io <= 'Z'; pu_io <= 'Z'; td_io <= 'Z';
    wait for 1 ns;
    check("pd_end", pd_io, 'L');
    check("pu_end", pu_io, 'H');
    check("td_end", td_io, 'Z');

    report "PASSED";
    wait;
  end process;
end architecture;
