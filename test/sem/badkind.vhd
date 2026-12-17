package badkind_pkg is
    alias high is std.standard.'1';
    disconnect badkind_pkg : bit after 1 ns;
end package;

entity badkind is
end entity;

architecture test of badkind is
    group grp_t is (signal <>);
    signal s1, s2 : bit;
    group grp : grp_t (s1, s2);
    subtype st is grp_t;
    attribute nodecl of s2 : signal is 1;
    component comp is
        port ( type t; x : in integer );
    end component;
begin
    b: block is
        disconnect b : bit after 1 ns;
    begin
    end block;

    assert grp_t = s1;
    assert nodecl(1) = 1;
    u: comp port map ( integer, 1 );
end architecture;
