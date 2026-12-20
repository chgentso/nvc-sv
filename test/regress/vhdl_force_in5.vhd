-- A force of mode in through an external name inside a package subprogram
-- must keep the targeted input port apart from its actual signal

package vhdl_force_in5_pkg is
    procedure drive_port;
end package;

package body vhdl_force_in5_pkg is
    procedure drive_port is
    begin
        << signal .vhdl_force_in5.u.i : bit >> <= force in '1';
    end procedure;
end package body;

-------------------------------------------------------------------------------

entity vhdl_force_in5_leaf is
    port ( i : in bit;
           o : out bit );
end entity;

architecture test of vhdl_force_in5_leaf is
begin
    o <= i;
end architecture;

-------------------------------------------------------------------------------

use work.vhdl_force_in5_pkg.all;

entity vhdl_force_in5 is
end entity;

architecture test of vhdl_force_in5 is
    signal a, b : bit := '0';
begin
    u: entity work.vhdl_force_in5_leaf port map ( i => a, o => b );

    check: process is
    begin
        wait for 1 ns;
        drive_port;
        wait for 0 ns;
        assert << signal .vhdl_force_in5.u.i : bit >> = '1';
        wait for 0 ns;
        assert b = '1';
        assert a = '0';
        << signal .vhdl_force_in5.u.i : bit >> <= release in;
        wait for 0 ns;
        wait for 0 ns;
        assert b = '0';
        assert a = '0';
        wait;
    end process;
end architecture;
