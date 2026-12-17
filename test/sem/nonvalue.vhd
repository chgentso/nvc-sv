package nonvalue_pkg is
    constant k : integer := 1;
end package;

use work.nonvalue_pkg;

entity nonvalue is
end entity;

architecture test of nonvalue is
    type small is range test;                           -- Error
    subtype w is integer range 0 to nonvalue_pkg'high;  -- Error
    signal s : bit_vector(2 to nonvalue_pkg);           -- Error
    subtype p is work.nonvalue_pkg.all;                 -- Error
    constant c : integer := nonvalue_pkg + 1;           -- Error
begin
    g: for i in test generate                           -- Error
    end generate;

    p1: process is
        variable x : integer;
    begin
        x := nonvalue'pos(1);                           -- Error
        x := integer'succ(nonvalue);                    -- Error
        if test = 1 then                                -- Error
        end if;
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

package nonvalue_pkg2 is
    type bvv is array (natural range <>) of bit_vector;
    type bva is array (natural range <>) of bvv;
    procedure proc (x : in bva);
    procedure test;
end package;

package body nonvalue_pkg2 is
    procedure proc (x : in bva) is
    begin
    end procedure;

    procedure test is
    begin
        proc((0 => nonvalue_pkg2, 1 => nonvalue_pkg2));  -- Error
    end procedure;
end package body;
