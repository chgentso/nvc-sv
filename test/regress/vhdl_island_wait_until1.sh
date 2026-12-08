set -xe

# B2: `wait until <edge>` as the first statement of an endless process is
# fused as a clock-only VIPROC_FF process without an initial action.
# `wait until <edge>` as the last statement stays rejected (runs once at t=0).

cat >wait_until1.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity wu_dut is
    port (
        clk   : in  std_logic;
        rst   : in  std_logic;
        din   : in  std_logic_vector(7 downto 0);
        q_pos : out std_logic_vector(7 downto 0);
        q_neg : out std_logic_vector(7 downto 0);
        q_sum : out std_logic_vector(7 downto 0)
    );
end entity;

architecture rtl of wu_dut is
    signal r_pos  : std_logic_vector(7 downto 0) := x"11";
    signal r_neg  : std_logic_vector(7 downto 0) := x"22";
    signal r_norm : std_logic_vector(7 downto 0) := x"33";
begin
    -- B2: wait until rising_edge(clk) as first statement
    p_wu_pos : process is
    begin
        wait until rising_edge(clk);
        if rst = '1' then
            r_pos <= x"00";
        else
            r_pos <= din xor x"5A";
        end if;
    end process;

    -- B2: wait until falling_edge(clk) as first statement
    p_wu_neg : process is
    begin
        wait until falling_edge(clk);
        r_neg <= r_pos xor x"A5";
    end process;

    -- Normal sensitivity-list FF sharing the rising_edge(clk) domain
    p_ff_norm : process (clk) is
    begin
        if rising_edge(clk) then
            r_norm <= r_pos;
        end if;
    end process;

    -- Comb process reading all three
    p_comb : process (r_pos, r_neg, r_norm) is
    begin
        q_pos <= r_pos;
        q_neg <= r_neg;
        q_sum <= std_logic_vector(unsigned(r_pos) + unsigned(r_neg) + unsigned(r_norm));
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity wait_until1 is
end entity;

architecture tb of wait_until1 is
    signal clk   : std_logic := '0';
    signal rst   : std_logic := '1';
    signal din   : std_logic_vector(7 downto 0) := x"00";
    signal q_pos : std_logic_vector(7 downto 0);
    signal q_neg : std_logic_vector(7 downto 0);
    signal q_sum : std_logic_vector(7 downto 0);
    signal q_last : std_logic_vector(7 downto 0) := x"FF";
begin
    dut : entity work.wu_dut
        port map (clk => clk, rst => rst, din => din,
                  q_pos => q_pos, q_neg => q_neg, q_sum => q_sum);

    -- wait until as last statement (runs once at t=0 -> must stay rejected)
    p_wu_last : process is
    begin
        q_last <= din;
        wait until rising_edge(clk);
    end process;

    p_mon : process (q_pos, q_neg, q_sum, q_last) is
        variable delta_cnt : integer := 0;
        variable last_t    : time := -1 ns;
    begin
        if now /= last_t then
            last_t := now;
            delta_cnt := 0;
        else
            delta_cnt := delta_cnt + 1;
        end if;
        report "MON t=" & time'image(now) & " d=" & integer'image(delta_cnt)
            & " pos=" & to_hstring(q_pos)
            & " neg=" & to_hstring(q_neg)
            & " sum=" & to_hstring(q_sum)
            & " last=" & to_hstring(q_last);
    end process;

    p_stim : process is
    begin
        for i in 1 to 6 loop
            wait for 5 ns;
            if i = 2 then
                rst <= '0';
            end if;
            din <= std_logic_vector(to_unsigned(i * 19, 8));
            clk <= '1';
            wait for 5 ns;
            clk <= '0';
        end loop;
        wait for 5 ns;
        wait;
    end process;
end architecture;
VHDL_EOF

nvc --std=2008 -a wait_until1.vhd
NVC_DUMP_ISLANDS=1 nvc --std=2008 -e wait_until1 >dump.log 2>&1

# All 4 DUT processes (including both wait-until-first FFs) fuse into 1 island
grep -q 'VHDL_ISLAND_ELAB: WORK.WAIT_UNTIL1.DUT islands=1 fused_procs=4/4' dump.log

NVC_RTL_ISLANDS=off nvc --std=2008 -r wait_until1 >ref.log 2>&1
nvc --std=2008 -r wait_until1 >def.log 2>&1
nvc --std=2008 -r --no-island-fast wait_until1 >nofast.log 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r wait_until1 >nospec.log 2>&1

diff -u ref.log def.log
diff -u ref.log nofast.log
diff -u ref.log nospec.log
