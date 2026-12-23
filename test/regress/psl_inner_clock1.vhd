library ieee;
use ieee.std_logic_1164.all;

entity psl_inner_clock1 is
end entity;

architecture test of psl_inner_clock1 is
    signal clk, clk2 : std_logic := '0';
    signal rst       : std_logic := '0';
    signal req, ack  : std_logic := '0';
    signal a, b      : std_logic := '0';
begin

    stim: process is
    begin
        for i in 0 to 11 loop
            rst <= '0';
            req <= '0';
            ack <= '0';
            a   <= '1';
            b   <= '0';
            case i is
                when 1 =>
                    req <= '1';
                when 3 =>
                    ack <= '1';
                when 5 =>
                    req <= '1';
                    a   <= '0';
                    rst <= '1';
                when 7 =>
                    a   <= '0';
                    rst <= '1';
                when 9 =>
                    b <= '1';
                when others =>
                    null;
            end case;
            wait for 5 ns;
            clk <= '1';
            if i mod 2 = 0 then
                clk2 <= '1';
            end if;
            wait for 3 ns;
            clk  <= '0';
            clk2 <= '0';
            wait for 2 ns;
        end loop;
        wait;
    end process;

    -- No default clock declaration in this design unit: inner @clock on
    -- always, never, and eventually! is hoisted as the directive's clock.
    p_impl: assert always (not rst and req -> not is_x(ack)) @ rising_edge(clk);
    p_abort: assert always (a = '1') abort (rst = '1') @ rising_edge(clk);
    p_sync: assert always (req -> eventually! ack) sync_abort (rst = '1') @ rising_edge(clk);
    p_async: assert always (req -> eventually! ack) async_abort (rst = '1') @ rising_edge(clk);
    p_never: assert never {req; req} @ rising_edge(clk);
    p_ev: assert eventually! (b = '1') @ rising_edge(clk);
    p_clk2: assert always (a = '1') @ rising_edge(clk2);

end architecture;
