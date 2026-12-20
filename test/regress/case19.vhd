-- Copyright (C) 2026  Christos Gentsos
-- Globally static case choices referencing generics (accepted as an
-- extension with --relaxed): bounds checking must defer until elaboration
-- instead of failing with a fatal constant-folding error during analysis.

entity case19_dut is
    generic (
        N : positive := 8;
        K : positive := 2
    );
    port (
        sel : in  natural range 0 to N + 1;
        res : out integer
    );
end entity;

architecture rtl of case19_dut is
begin
    process (sel) is
    begin
        case sel is
            when (N + 1) =>
                res <= 100;
            when (N) =>
                res <= 50;
            when (N - 1) downto (K + 1) =>
                res <= 20;
            when (K) downto 1 =>
                res <= 10;
            when others =>
                res <= 0;
        end case;
    end process;
end architecture;

entity case19 is
end entity;

architecture test of case19 is
    signal sel1 : natural range 0 to 9 := 0;
    signal res1 : integer;
    signal sel2 : natural range 0 to 7 := 0;
    signal res2 : integer;
begin
    dut1 : entity work.case19_dut
        generic map (N => 8, K => 2)
        port map (sel => sel1, res => res1);

    dut2 : entity work.case19_dut
        generic map (N => 6, K => 1)
        port map (sel => sel2, res => res2);

    stim : process is
    begin
        sel1 <= 9; wait for 1 ns; assert res1 = 100 report "dut1 sel=9";
        sel1 <= 8; wait for 1 ns; assert res1 = 50  report "dut1 sel=8";
        sel1 <= 7; wait for 1 ns; assert res1 = 20  report "dut1 sel=7";
        sel1 <= 3; wait for 1 ns; assert res1 = 20  report "dut1 sel=3";
        sel1 <= 2; wait for 1 ns; assert res1 = 10  report "dut1 sel=2";
        sel1 <= 1; wait for 1 ns; assert res1 = 10  report "dut1 sel=1";
        sel1 <= 0; wait for 1 ns; assert res1 = 0   report "dut1 sel=0";

        sel2 <= 7; wait for 1 ns; assert res2 = 100 report "dut2 sel=7";
        sel2 <= 6; wait for 1 ns; assert res2 = 50  report "dut2 sel=6";
        sel2 <= 5; wait for 1 ns; assert res2 = 20  report "dut2 sel=5";
        sel2 <= 2; wait for 1 ns; assert res2 = 20  report "dut2 sel=2";
        sel2 <= 1; wait for 1 ns; assert res2 = 10  report "dut2 sel=1";
        sel2 <= 0; wait for 1 ns; assert res2 = 0   report "dut2 sel=0";

        wait;
    end process;
end architecture;
