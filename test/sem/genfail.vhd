package gp is
    generic ( type g );
end package;

package outer is
    type t is range 0 to 3;
    package inst is new work.gp generic map (t => integer);
end package;

entity e1 is
    generic ( package p is new work.missing_pkg generic map (<>) );
    port ( x : in p.word_t );
end entity;
