entity psl_inner_clock2 is
end entity;

architecture test of psl_inner_clock2 is
    signal clk, a, b : bit := '0';
begin

    stim: process is
    begin
        for i in 0 to 7 loop
            a <= '1';
            b <= '0';
            case i is
                when 2 => a <= '0';
                when 4 => b <= '1';
                when others => null;
            end case;
            wait for 5 ns;
            clk <= '1';
            wait for 3 ns;
            clk <= '0';
            wait for 2 ns;
        end loop;
        wait;
    end process;

    -- Fails at 25 ns (cycle 2) when a = '0'
    p1: assert always (a = '1') @ rising_edge(clk) report "p1";

    -- Fails at 45 ns (cycle 4) when {a; b} matches in cycles 3 and 4
    p2: assert never {a; b} @ rising_edge(clk) report "p2";

end architecture;
