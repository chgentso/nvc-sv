entity incbind_and is
    port ( a, b : in bit; o : out bit );
end entity;
architecture a of incbind_and is
begin
    o <= a and b;
end architecture;
entity incbind is
end entity;
architecture a of incbind is
    component incbind_and is
        port ( a, b : in bit; o : out bit );
    end component;
    signal x, y : bit;
begin
    u: component incbind_and port map ( x, x, y );
end architecture;
configuration incbind_cfg of incbind is
    for a
        for u : incbind_and
            port map ( b => delay_length );   -- Error
        end for;
    end for;
end configuration;
