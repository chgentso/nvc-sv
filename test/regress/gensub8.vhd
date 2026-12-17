entity sub is
    generic ( type t;
              function f return t;
              function "=" (l, r : t) return boolean is <> );
    port ( i : in sub.t := sub.f;       -- Expanded names in the entity
           o : out boolean );
end entity;

architecture test of sub is
begin
    o <= i = sub.f;
end architecture;

-------------------------------------------------------------------------------

entity gensub8 is
end entity;

architecture test of gensub8 is
    function five return integer is
    begin
        return 5;
    end function;

    signal x : integer := 5;
    signal y : boolean;
begin

    u: entity work.sub
        generic map ( t => integer, f => five )
        port map ( x, y );

    check: process is
    begin
        wait for 1 ns;
        assert y;
        x <= 6;
        wait for 1 ns;
        assert not y;
        report "done";
        wait;
    end process;

end architecture;
