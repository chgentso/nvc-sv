library ieee;
use ieee.std_logic_1164.all;

entity vhdl_assert_cov1_dut is
    port (
        clk       : in  std_logic;
        a         : in  std_logic;
        b         : in  std_logic;
        en_c      : in  std_logic;
        fail_c    : in  std_logic;
        en_ff     : in  std_logic;
        ok_ff     : in  std_logic;
        conc_fail : in  std_logic;
        vec       : in  std_logic_vector(3 downto 0);
        comb_out  : out std_logic;
        q_out     : out std_logic_vector(3 downto 0)
    );
end entity;

architecture rtl of vhdl_assert_cov1_dut is
    signal comb_sig : std_logic;
begin
    comb_chk : process (a, b, en_c, fail_c) is
    begin
        comb_sig <= a xor b;
        lbl_comb_eq : assert a = b report "comb eq failed" severity error;
        assert fail_c = '0' report "comb fail_c" severity error;
        if en_c = '1' then
            lbl_comb_zero : assert false report "unreachable" severity error;
        end if;
        if a = '1' then
            report "comb report note" severity note;
        end if;
    end process;

    ff_chk : process (clk) is
    begin
        if rising_edge(clk) then
            comb_out <= comb_sig;
            q_out <= vec;
            if en_ff = '1' then
                lbl_ff_en : assert ok_ff = '1'
                    report "ff ok_ff failed" severity error;
                for k in 0 to 3 loop
                    assert vec(k) = '1'
                        report "vec bit failed" severity error;
                    lbl_loop_true : assert k >= 0
                        report "never" severity error;
                end loop;
            end if;
        end if;
    end process;

    conc_lbl : assert conc_fail = '0' report "conc fail" severity error;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_assert_cov1_ff is
    port (
        clk   : in  std_logic;
        en_ff : in  std_logic;
        ok_ff : in  std_logic;
        vec   : in  std_logic_vector(3 downto 0);
        q_ff  : out std_logic_vector(3 downto 0)
    );
end entity;

architecture rtl of vhdl_assert_cov1_ff is
begin
    ff_only : process (clk) is
    begin
        if rising_edge(clk) then
            q_ff <= vec;
            if en_ff = '1' then
                lbl_mode_a : assert ok_ff = '1'
                    report "mode a ok_ff failed" severity error;
                for k in 0 to 3 loop
                    lbl_mode_a_true : assert k >= 0
                        report "never" severity error;
                end loop;
            end if;
        end if;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity vhdl_assert_cov1 is
end entity;

architecture tb of vhdl_assert_cov1 is
    signal clk       : std_logic := '0';
    signal a         : std_logic := '0';
    signal b         : std_logic := '0';
    signal en_c      : std_logic := '0';
    signal fail_c    : std_logic := '0';
    signal en_ff     : std_logic := '0';
    signal ok_ff     : std_logic := '1';
    signal conc_fail : std_logic := '0';
    signal vec       : std_logic_vector(3 downto 0) := "1111";
    signal comb_out  : std_logic;
    signal q_out     : std_logic_vector(3 downto 0);
    signal q_ff      : std_logic_vector(3 downto 0);
    signal ext_fail  : std_logic := '0';
    signal never_sig : std_logic := '0';
begin
    dut : entity work.vhdl_assert_cov1_dut
        port map (
            clk       => clk,
            a         => a,
            b         => b,
            en_c      => en_c,
            fail_c    => fail_c,
            en_ff     => en_ff,
            ok_ff     => ok_ff,
            conc_fail => conc_fail,
            vec       => vec,
            comb_out  => comb_out,
            q_out     => q_out
        );

    ff_dut : entity work.vhdl_assert_cov1_ff
        port map (
            clk   => clk,
            en_ff => en_ff,
            ok_ff => ok_ff,
            vec   => vec,
            q_ff  => q_ff
        );

    stim : process is
    begin
        -- Cycle 0: init, en_ff=0, conc_fail=0, a=b='0'
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        -- Cycle 1: en_ff=1, ok_ff=1, vec="1111" (pass), a='1', b='1'
        a     <= '1';
        b     <= '1';
        en_ff <= '1';
        ok_ff <= '1';
        vec   <= "1111";
        lbl_ext_pass : assert ext_fail = '0' severity error;
        report "ext report note" severity note;
        if never_sig = '1' then
            lbl_ext_zero : assert false severity error;
        end if;
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        -- Cycle 2: en_ff=1, ok_ff=0 (FF assert fails -> Mode A deopt!),
        --          vec="1101" (3 pass + 1 fail), fail_c='1' (comb fail), conc_fail='1'
        a         <= '1';
        b         <= '0';
        fail_c    <= '1';
        conc_fail <= '1';
        ok_ff     <= '0';
        vec       <= "1101";
        ext_fail  <= '1';
        wait for 5 ns;
        assert ext_fail = '0' report "ext fail" severity error;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';

        -- Cycle 3: back to clean passing values (verify Mode A/B recovery)
        a         <= '0';
        b         <= '0';
        fail_c    <= '0';
        conc_fail <= '0';
        ok_ff     <= '1';
        vec       <= "1111";
        ext_fail  <= '0';
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        clk <= '0';
        wait;
    end process;
end architecture;
