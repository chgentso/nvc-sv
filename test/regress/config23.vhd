-- Names made visible by a use clause in the architecture declarative part
-- are visible in the block configuration (LRM 3.4.2).

package config23_pkg is
    type mode_t is (quiet, trace);
    constant width_c : integer := 3;
end package;

use work.config23_pkg.all;

entity config23_sub is
    generic (m : mode_t := quiet; n : integer := 1);
end entity;

architecture a of config23_sub is
begin
    process is
    begin
        assert m = trace;
        assert n = 3;
        wait;
    end process;
end architecture;

entity config23_tb is
end entity;

architecture bench of config23_tb is
    use work.config23_pkg.all;
    component sub is
        generic (m : mode_t := quiet; n : integer := 1);
    end component;
begin
    u : sub;
end architecture;

configuration config23 of config23_tb is
    for bench
        for u : sub
            use entity work.config23_sub(a)
                generic map (m => trace, n => width_c);
        end for;
    end for;
end configuration;
