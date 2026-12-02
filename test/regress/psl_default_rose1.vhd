-- IEEE 1850-2010 5.3: default clock declaration using rose() with
-- --psl comments and single-cycle braced SERE implication.
library ieee;
use ieee.std_logic_1164.all;

entity psl_default_rose1 is
end entity;

architecture test of psl_default_rose1 is
    signal tb_clk       : std_logic := '0';
    signal tb_log_wr_o  : std_logic := '0';
    signal tb_fifo_rd_o : std_logic := '0';
begin
    -- psl default clock is rose(tb_clk);
    -- psl not_rd_when_wr: assert always {tb_log_wr_o = '1'} -> {tb_fifo_rd_o = '0'};
    -- psl not_wr_when_rd: assert always {tb_fifo_rd_o = '1'} -> {tb_log_wr_o = '0'};

    stim: process is
    begin
        -- Edge 1 (5 ns): wr=1, rd=0
        tb_log_wr_o <= '1'; tb_fifo_rd_o <= '0';
        wait for 5 ns; tb_clk <= '1'; wait for 5 ns; tb_clk <= '0';

        -- Edge 2 (15 ns): wr=0, rd=1
        tb_log_wr_o <= '0'; tb_fifo_rd_o <= '1';
        wait for 5 ns; tb_clk <= '1'; wait for 5 ns; tb_clk <= '0';

        -- Off-edge overlap before rising edge: must not fire on falling edge
        tb_log_wr_o <= '1'; tb_fifo_rd_o <= '1';
        wait for 2 ns;
        tb_log_wr_o <= '0'; tb_fifo_rd_o <= '0';
        wait for 3 ns; tb_clk <= '1'; wait for 5 ns; tb_clk <= '0';
        wait;
    end process;
end architecture;
