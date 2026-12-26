set -xe

# Regression test: a held Mode-A VHDL island flip-flop signal (starting at 'U')
# assigned '0' has v == cur (0 == 0) in the packed Mode-A state slot before
# island_spec_ff_unhold runs.  island_spec_ff_unhold must OR the unheld write
# signal bits into the domain dirty mask so island_commit_vhdl_domain_mask
# commits the 'U' -> '0' transition instead of skipping it.

cat >unhold_dirty.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;

entity unhold_dut is
    port (
        clk : in  std_logic;
        d   : in  std_logic;
        q0  : out std_logic;
        q1  : out std_logic_vector(3 downto 0)
    );
end entity;

architecture rtl of unhold_dut is
    signal r_init : std_logic := '0';
    signal r_u    : std_logic;                      -- starts 'U' (held in Mode A)
    signal r_uv   : std_logic_vector(3 downto 0);   -- starts "UUUU" (held in Mode A)
begin
    process (clk) is
    begin
        if rising_edge(clk) then
            r_init <= d;
            r_u    <= '0';
            r_uv   <= "0000";
        end if;
    end process;

    q0 <= r_u xor r_init;
    q1 <= r_uv;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity unhold_tb is end entity;

architecture sim of unhold_tb is
    signal clk : std_logic := '0';
    signal d   : std_logic := '0';
    signal q0  : std_logic;
    signal q1  : std_logic_vector(3 downto 0);
begin
    dut : entity work.unhold_dut port map (clk, d, q0, q1);

    stim : process is
    begin
        wait for 5 ns;
        report "T0 q0=" & std_logic'image(q0) & " q1=" & to_string(q1);
        clk <= '1';
        wait for 5 ns;
        report "T1 q0=" & std_logic'image(q0) & " q1=" & to_string(q1);
        clk <= '0'; d <= '1';
        wait for 5 ns;
        clk <= '1';
        wait for 5 ns;
        report "T2 q0=" & std_logic'image(q0) & " q1=" & to_string(q1);
        wait;
    end process;
end architecture;
VHDL_EOF

nvc --std=2008 --work=w_off -a unhold_dirty.vhd
nvc --std=2008 --work=w_off --rtl-islands=off -e unhold_tb -r 2>&1 | grep 'T[012] q0=' > off.log

nvc --std=2008 --work=w_stress -a unhold_dirty.vhd
nvc --std=2008 --work=w_stress -e unhold_tb
NVC_ISLAND_SPEC_STRESS=2 NVC_ISLAND_SPEC_START=0 nvc --std=2008 --work=w_stress -r unhold_tb 2>&1 | grep 'T[012] q0=' > stress.log

nvc --std=2008 --work=w_speca -a unhold_dirty.vhd
nvc --std=2008 --work=w_speca -e unhold_tb
NVC_ISLAND_SPEC_FORCE=A nvc --std=2008 --work=w_speca -r unhold_tb 2>&1 | grep 'T[012] q0=' > speca.log

diff -u off.log stress.log
diff -u off.log speca.log
grep -q "T1 q0='0' q1=0000" stress.log
grep -q "T2 q0='1' q1=0000" stress.log
