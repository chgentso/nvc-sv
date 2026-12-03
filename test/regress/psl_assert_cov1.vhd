library ieee;
use ieee.std_logic_1164.all;

entity psl_assert_cov1_dut is
    port (
        clk        : in  std_logic;
        rst        : in  std_logic;
        req        : in  std_logic;
        ack        : in  std_logic;
        en         : in  std_logic;
        ok         : in  std_logic;
        err        : in  std_logic;
        a_seq      : in  std_logic;
        b_seq      : in  std_logic;
        one_a      : in  std_logic;
        one_b      : in  std_logic;
        never_trig : in  std_logic;
        q_ack      : out std_logic
    );
end entity;

architecture rtl of psl_assert_cov1_dut is
begin
    process (clk) is
    begin
        if rising_edge(clk) then
            q_ack <= ack;
        end if;
    end process;

    default clock is rising_edge(clk);

    p_ov        : assert always (req = '1' |-> ack = '1');
    p_nov       : assert always (req = '1' |=> ack = '1');
    p_impl      : assert always (en = '1' -> ok = '1');
    p_never_b   : assert never err = '1';
    p_never_seq : assert never {a_seq = '1'; b_seq = '1'};
    p_assume    : assume always (rst = '1' -> req = '0');
    p_bare      : assert (one_a = '1' |-> one_b = '1');
    p_always_ok : assert always one_a = '1';
    p_vac_only  : assert always (never_trig = '1' -> ok = '1');
    c_hit       : cover {req = '1'; ack = '1'};
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity psl_assert_cov1_idle is
    port (
        idle_clk : in  std_logic;
        req      : in  std_logic;
        q_idle   : out std_logic
    );
end entity;

architecture rtl of psl_assert_cov1_idle is
begin
    process (idle_clk) is
    begin
        if rising_edge(idle_clk) then
            q_idle <= req;
        end if;
    end process;

    default clock is rising_edge(idle_clk);
    p_zero : assert always (req = '1');
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity psl_assert_cov1 is
end entity;

architecture tb of psl_assert_cov1 is
    signal clk        : std_logic := '0';
    signal idle_clk   : std_logic := '0';
    signal rst        : std_logic := '1';
    signal req        : std_logic := '0';
    signal ack        : std_logic := '0';
    signal en         : std_logic := '0';
    signal ok         : std_logic := '1';
    signal err        : std_logic := '0';
    signal a_seq      : std_logic := '0';
    signal b_seq      : std_logic := '0';
    signal one_a      : std_logic := '1';
    signal one_b      : std_logic := '1';
    signal never_trig : std_logic := '0';
    signal q_ack      : std_logic;
    signal q_idle     : std_logic;
begin
    dut : entity work.psl_assert_cov1_dut
        port map (
            clk        => clk,
            rst        => rst,
            req        => req,
            ack        => ack,
            en         => en,
            ok         => ok,
            err        => err,
            a_seq      => a_seq,
            b_seq      => b_seq,
            one_a      => one_a,
            one_b      => one_b,
            never_trig => never_trig,
            q_ack      => q_ack
        );

    idle_dut : entity work.psl_assert_cov1_idle
        port map (
            idle_clk => idle_clk,
            req      => req,
            q_idle   => q_idle
        );

    -- Standard (non-island) PSL assertion outside DUT (wait-driven clk block)
    default clock is rising_edge(clk);
    p_fallback : assert always (req = '1' -> ack = '1');

    -- Force non-island fallback on a copy with wait inside a block
    fallback_blk : block is
    begin
        -- Keep clk stimulus non-island and test PSL in standard path too
        stim : process is
            procedure step(
                c_rst, c_req, c_ack, c_en, c_ok, c_err, c_a, c_b : std_logic
            ) is
            begin
                rst   <= c_rst;
                req   <= c_req;
                ack   <= c_ack;
                en    <= c_en;
                ok    <= c_ok;
                err   <= c_err;
                a_seq <= c_a;
                b_seq <= c_b;
                wait for 5 ns;
                clk <= '1';
                wait for 5 ns;
                clk <= '0';
            end procedure;
        begin
            -- Tick 0: rst=1, req=0, ack=0, en=0, ok=1, err=0, a=0, b=0
            step('1', '0', '0', '0', '1', '0', '0', '0');
            -- Tick 1: rst=0, req=1, ack=1, en=1, ok=1, err=0, a=1, b=0
            step('0', '1', '1', '1', '1', '0', '1', '0');
            -- Tick 2: rst=0, req=1, ack=0, en=1, ok=0, err=1, a=0, b=0
            step('0', '1', '0', '1', '0', '1', '0', '0');
            -- Tick 3: rst=0, req=1, ack=1, en=1, ok=1, err=0, a=1, b=0
            step('0', '1', '1', '1', '1', '0', '1', '0');
            -- Tick 4: rst=0, req=0, ack=1, en=0, ok=1, err=0, a=0, b=1
            step('0', '0', '1', '0', '1', '0', '0', '1');
            -- Tick 5: rst=0, req=1, ack=0, en=0, ok=1, err=0, a=0, b=0
            step('0', '1', '0', '0', '1', '0', '0', '0');
            -- Tick 6: rst=0, req=0, ack=1, en=1, ok=1, err=0, a=0, b=0
            step('0', '0', '1', '1', '1', '0', '0', '0');
            -- Tick 7: rst=1, req=1, ack=1, en=0, ok=0, err=0, a=0, b=0
            step('1', '1', '1', '0', '0', '0', '0', '0');
            wait;
        end process;
    end block;
end architecture;
