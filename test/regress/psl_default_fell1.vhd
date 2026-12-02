-- IEEE 1850-2010 5.3: default clock declaration using fell() with
-- --psl comments and single-cycle braced SERE implication.
library ieee;
use ieee.std_logic_1164.all;

entity psl_default_fell1 is
end entity;

architecture test of psl_default_fell1 is
    signal tb_clk       : std_logic := '0';
    signal tb_log_wr_o  : std_logic := '0';
    signal tb_fifo_rd_o : std_logic := '0';

    -- psl default clock is fell(tb_clk);
begin
    -- psl not_rd_when_wr: assert always {tb_log_wr_o = '1'} -> {tb_fifo_rd_o = '0'} report "not_rd_when_wr";
    -- psl not_wr_when_rd: assert always {tb_fifo_rd_o = '1'} -> {tb_log_wr_o = '0'} report "not_wr_when_rd";

    stim: process is
    begin
        -- Rising edge at 5 ns with both '1' must be ignored (clock is fell)
        tb_log_wr_o <= '1'; tb_fifo_rd_o <= '1';
        wait for 5 ns; tb_clk <= '1';
        wait for 3 ns;
        -- Cleared before falling edge at 10 ns -> must pass
        tb_log_wr_o <= '1'; tb_fifo_rd_o <= '0';
        wait for 2 ns; tb_clk <= '0';
        wait for 5 ns;

        -- Next falling edge at 20 ns with both '1' -> both fail
        tb_clk <= '1';
        wait for 5 ns;
        tb_log_wr_o <= '1'; tb_fifo_rd_o <= '1';
        tb_clk <= '0';
        wait for 5 ns;
        wait;
    end process;
end architecture;
