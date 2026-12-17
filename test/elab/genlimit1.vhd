entity genlimit1 is
end entity;

architecture test of genlimit1 is
    signal s : bit;
begin

    g1: for i in integer'low to 1 generate    -- Error
        s <= '1';
    end generate;

    g2: for i in 1 to 0 generate        -- OK
        s <= '1';
    end generate;

    g3: for i in 0 downto integer'low + 1 generate  -- Error
        s <= '1';
    end generate;

end architecture;
