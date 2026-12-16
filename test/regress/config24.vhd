-- A configuration specification without a generic map leaves a generic
-- without a default value for the configuration declaration to supply
-- (incremental binding, LRM 7.3.2.1)

entity config24_reg is
    generic (t_setup : time; w : integer := 1);
end entity;

architecture g of config24_reg is
begin
    process is
    begin
        assert t_setup = 3 ns;
        assert w = 1;
        wait;
    end process;
end architecture;

entity config24_tb is
end entity;

architecture t of config24_tb is
    component reg is
        generic (w : integer := 1);
    end component;
    for u : reg use entity work.config24_reg(g);
begin
    u : reg;
end architecture;

configuration config24 of config24_tb is
    for t
        for u : reg
            generic map (t_setup => 3 ns);
        end for;
    end for;
end configuration;
