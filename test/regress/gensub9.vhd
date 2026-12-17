-- An open actual for a generic subprogram takes its default

package gensub9_pkg is
    function twice_default (x : integer) return integer;
end package;

package body gensub9_pkg is
    function twice_default (x : integer) return integer is
    begin
        return 2 * x;
    end function;
end package body;

use work.gensub9_pkg.all;

entity gensub9_sub is
    generic ( function twice (x : integer) return integer is twice_default );
end entity;

architecture a of gensub9_sub is
begin
    process is
    begin
        assert twice(5) = 10;
        report "ok";
        wait;
    end process;
end architecture;

entity gensub9 is
end entity;

architecture test of gensub9 is
begin
    u : entity work.gensub9_sub generic map ( open );
end architecture;
