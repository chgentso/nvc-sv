-- Names through two levels of package generics (including when the
-- intermediate generic package has no declarations of its own)

package genpack23_a is
    generic ( x : integer := 55 );
    constant k : integer := x + 100;
    function plus_one return integer;
end package;

package body genpack23_a is
    function plus_one return integer is
    begin
        return x + 1;
    end function;
end package body;

package genpack23_b is
    generic ( package p is new work.genpack23_a generic map ( <> ) );
end package;

package genpack23_b2 is
    generic ( package p is new work.genpack23_a generic map ( <> ) );
    use p.all;
    constant d : integer := k * 2;
    function plus_two return integer;
end package;

package body genpack23_b2 is
    function plus_two return integer is
    begin
        return p.plus_one + 1;
    end function;
end package body;

package genpack23_c is
    generic ( package p is new work.genpack23_b generic map ( <> ) );
    function get_x return integer;
    function get_k return integer;
    function get_plus_one return integer;
end package;

package body genpack23_c is
    function get_x return integer is
    begin
        return p.p.x;
    end function;

    function get_k return integer is
    begin
        return p.p.k;
    end function;

    function get_plus_one return integer is
    begin
        return p.p.plus_one;
    end function;
end package body;

package genpack23_c2 is
    generic ( package q is new work.genpack23_b2 generic map ( <> ) );
    function get_sum return integer;
    function get_two return integer;
end package;

package body genpack23_c2 is
    function get_sum return integer is
    begin
        return q.p.k + q.d + q.p.x;
    end function;

    function get_two return integer is
    begin
        return q.plus_two;
    end function;
end package body;

package genpack23_ai is new work.genpack23_a generic map ( x => 7 );
package genpack23_bi is new work.genpack23_b generic map ( p => work.genpack23_ai );
package genpack23_ci is new work.genpack23_c generic map ( p => work.genpack23_bi );
package genpack23_b2i is new work.genpack23_b2 generic map ( p => work.genpack23_ai );
package genpack23_c2i is new work.genpack23_c2 generic map ( q => work.genpack23_b2i );

-------------------------------------------------------------------------------

entity genpack23 is
end entity;

architecture test of genpack23 is
begin
    process is
    begin
        assert work.genpack23_ci.get_x = 7;
        assert work.genpack23_ci.get_k = 107;
        assert work.genpack23_ci.get_plus_one = 8;
        assert work.genpack23_c2i.get_sum = 328;
        assert work.genpack23_c2i.get_two = 9;
        wait;
    end process;
end architecture;
