-- The architecture of a direct entity instantiation is needed at
-- elaboration, not at analysis (LRM 7.3.2.2)

entity bind1_leaf is
    port (x : in integer; y : out integer);
end entity;

entity bind1 is
end entity;

architecture test of bind1 is
    signal a, b : integer := 0;
begin
    -- Architecture analysed later in the file
    u : entity work.bind1_leaf(impl) port map (a, b);

    check : process is
    begin
        a <= 5;
        wait for 1 ns;
        assert b = 10;
        wait;
    end process;
end architecture;

architecture impl of bind1_leaf is
begin
    y <= x * 2;
end architecture;
