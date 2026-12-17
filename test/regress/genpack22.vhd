-- A package generic whose uninstantiated package has only a package
-- generic and no declarations

package genpack22_a is
    generic ( x : integer := 55 );
    constant twice : integer := 2 * x;
end package;

package genpack22_b is
    generic ( package p is new work.genpack22_a generic map ( x => 12 ) );
end package;

package genpack22_ai is new work.genpack22_a generic map ( x => 12 );

package genpack22_bi is new work.genpack22_b
    generic map ( p => work.genpack22_ai );

package genpack22_c is
    generic ( package q is new work.genpack22_b generic map ( <> ) );
    function get return integer;
end package;

package body genpack22_c is
    function get return integer is
    begin
        return 42;
    end function;
end package body;

package genpack22_ci is new work.genpack22_c
    generic map ( q => work.genpack22_bi );

-------------------------------------------------------------------------------

entity genpack22 is
end entity;

use work.genpack22_ci.all;

architecture test of genpack22 is
begin
    process is
    begin
        assert get = 42;
        assert work.genpack22_ai.twice = 24;
        wait;
    end process;
end architecture;
