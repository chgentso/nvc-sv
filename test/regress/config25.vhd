-- A configuration declaration with a use clause before its block
-- configuration

package config25_pkg is
    constant k : integer := 42;
end package;

entity config25_tb is
end entity;

architecture t of config25_tb is
begin
    process is
    begin
        assert work.config25_pkg.k = 42;
        report "ok";
        wait;
    end process;
end architecture;

configuration config25 of config25_tb is
    use work.config25_pkg.all;
    for t
    end for;
end configuration;
