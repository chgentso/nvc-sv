-- Analysis continues after these errors without crashing
entity recover1 is
end entity;

library missing_lib;                    -- Error

architecture a of recover1 is
    component comp is
    end component;
    for all : comp use entity missing_lib.ent;
begin
    block is                            -- Error
        generic ( g : integer );
        generic map ( 1, 2 );           -- Error
    begin
    end block;
end architecture;

-------------------------------------------------------------------------------

entity recover2 is
end entity;

architecture a of recover2 is
    component comp is
        port ( x : in bit );
    end component;
    for u1 : comp use entity work.recover1;      -- Error
begin
    comp port map ( '1' );                       -- Error
end architecture;

-------------------------------------------------------------------------------

entity recover4 is
end entity;

architecture a of recover4 is
    component comp is
        port ( x : in bit;
               package q is new work.nothing generic map (<>) );  -- Error
    end component;
    signal s : bit;
begin
    u: component comp port map ( x => s );
end architecture;

-------------------------------------------------------------------------------

architecture a of missing5 is           -- Error
    type t1 is ('0', '1');
    type t2 is ('0', 'Z');
begin
    process is
    begin
        assert '0' = '0';               -- Error
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

entity recover6 is
end entity;

architecture a of recover6 is
    component comp is
    end component;
    for : comp use open;                -- Error
    signal s : bit;
begin
    process is
    begin
        report s'foo;                   -- Error
        wait;
    end process;
end architecture;

-------------------------------------------------------------------------------

package recover7_pkg is
    generic ( type t; function f (x : t) return natural is <> );
    function wrap (x : t) return natural;
end package;

package body recover7_pkg is
    function wrap (x : t) return natural is
    begin
        return f(x);
    end function;
end package body;

entity recover7 is
end entity;

architecture a of recover7 is
    constant f : natural := 5;
    package i7 is new work.recover7_pkg
        generic map ( t => integer, f => f );  -- Error
    constant c : natural := i7.wrap(1);
begin
end architecture;

-------------------------------------------------------------------------------

entity recover8 is
end entity;

architecture a of recover8 is
    signal clk : bit;
    property p (const n : numeric) is always true;  -- Error
begin
    assert p(undefined_name);
end architecture;

-------------------------------------------------------------------------------

entity recover9 is
end entity;

architecture a of recover9 is
    package g9 is
        generic ( type t );
        procedure q (x : in t;
                     package r is new work.none generic map (<>));  -- Error
    end package;
    package i9 is new g9 generic map ( t => integer );  -- Error
begin
end architecture;
-------------------------------------------------------------------------------

library ieee;
use ieee.vital_timing.all;

entity recover3 is
    attribute vital_level0 of : entity is true;  -- Error
end entity;
