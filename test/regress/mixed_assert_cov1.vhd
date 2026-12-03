library ieee;
use ieee.std_logic_1164.all;

entity mixed_assert_cov1_vhdl_dut is
    port (
        clk      : in  std_logic;
        rst      : in  std_logic;
        req      : in  std_logic;
        ack      : in  std_logic;
        en       : in  std_logic;
        ok       : in  std_logic;
        vhdl_ok  : in  std_logic;
        never_en : in  std_logic;
        q_psl    : out std_logic
    );
end entity;

architecture rtl of mixed_assert_cov1_vhdl_dut is
begin
    ff_proc : process (clk) is
    begin
        if rising_edge(clk) then
            q_psl <= ack;
            if rst = '0' then
                vhdl_ff_ok : assert vhdl_ok = '1'
                    report "vhdl ff ok failure" severity error;
            end if;
            if never_en = '1' then
                vhdl_zero_ok : assert false
                    report "vhdl zero unreachable" severity error;
            end if;
        end if;
    end process;

    vhdl_conc_ok : assert not (en = '1' and ok = '0')
        report "vhdl conc ok failure" severity error;

    default clock is rising_edge(clk);

    psl_assert_req : assert always (req = '1' |=> ack = '1');
    psl_assume_ok  : assume always (en = '1' -> ok = '1');
    psl_cov_hit    : cover {req = '1'; ack = '1'};
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity mixed_assert_cov1 is
    generic (
        G_RUN : integer := 0
    );
end entity;

architecture tb of mixed_assert_cov1 is
    component mixed_assert_cov1_sv is
        port (
            clk     : in  std_logic;
            rst     : in  std_logic;
            req     : in  std_logic;
            ack     : in  std_logic;
            en      : in  std_logic;
            ok      : in  std_logic;
            sv_ok   : in  std_logic;
            vac_trg : in  std_logic;
            vac_ok  : in  std_logic;
            q_ack   : out std_logic
        );
    end component;

    signal clk      : std_logic := '0';
    signal rst      : std_logic := '1';
    signal req      : std_logic := '0';
    signal ack      : std_logic := '0';
    signal en       : std_logic := '0';
    signal ok       : std_logic := '1';
    signal vhdl_ok  : std_logic := '1';
    signal sv_ok    : std_logic := '1';
    signal vac_trg  : std_logic := '0';
    signal vac_ok   : std_logic := '1';
    signal never_en : std_logic := '0';
    signal q_psl    : std_logic;
    signal q_ack    : std_logic;
begin
    u_vhdl : entity work.mixed_assert_cov1_vhdl_dut
        port map (
            clk      => clk,
            rst      => rst,
            req      => req,
            ack      => ack,
            en       => en,
            ok       => ok,
            vhdl_ok  => vhdl_ok,
            never_en => never_en,
            q_psl    => q_psl
        );

    u_sv : component mixed_assert_cov1_sv
        port map (
            clk     => clk,
            rst     => rst,
            req     => req,
            ack     => ack,
            en      => en,
            ok      => ok,
            sv_ok   => sv_ok,
            vac_trg => vac_trg,
            vac_ok  => vac_ok,
            q_ack   => q_ack
        );

    stim : process is
        procedure step(
            v_rst, v_req, v_ack, v_en, v_ok : std_logic;
            v_vhdl_ok, v_sv_ok, v_vac_trg, v_vac_ok : std_logic
        ) is
        begin
            rst     <= v_rst;
            req     <= v_req;
            ack     <= v_ack;
            en      <= v_en;
            ok      <= v_ok;
            vhdl_ok <= v_vhdl_ok;
            sv_ok   <= v_sv_ok;
            vac_trg <= v_vac_trg;
            vac_ok  <= v_vac_ok;
            wait for 5 ns;
            clk <= '1';
            wait for 5 ns;
            clk <= '0';
        end procedure;
    begin
        if G_RUN = 0 then
            -- Tick 1: reset active (SV concurrent disabled; PSL vacuous)
            step('1', '0', '0', '0', '1', '1', '1', '0', '1');
            -- Tick 2: req=1, en=1, ok=1 (starts req|=>ack, PSL & SV assume pass)
            step('0', '1', '0', '1', '1', '1', '1', '0', '1');
            -- Tick 3: req=1, ack=1, en=1, ok=0, vhdl_ok=0, sv_ok=0
            step('0', '1', '1', '1', '0', '0', '0', '0', '1');
            -- Tick 4: req=0, ack=1, en=0, ok=1, vhdl_ok=1, sv_ok=1
            step('0', '0', '1', '0', '1', '1', '1', '0', '1');
            -- Tick 5: idle settle
            step('0', '0', '0', '0', '1', '1', '1', '0', '1');
        else
            -- Second run exercises vac_trg -> vac_ok non-vacuous pass
            step('0', '0', '0', '0', '1', '1', '1', '1', '1');
        end if;
        wait;
    end process;
end architecture;
