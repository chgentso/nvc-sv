set -xe

# B3: split VHDL island shape reject reasons into constant, wait until,
# multi-wait, and wait for so --dump-islands census is directly readable.

cat >shape_reason1.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;

entity shape_reason1 is
end entity;

architecture tb of shape_reason1 is
    signal clk, a, b, c, d, e : std_logic := '0';
begin
    -- FF process so the block forms an island
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            e <= a;
        end if;
    end process;

    -- Unconditional wait; with report (no signal writes -> stays shape: constant)
    p_const_nowrite : process is
    begin
        report "init";
        wait;
    end process;

    -- wait until non-edge condition
    p_wait_until : process is
    begin
        wait until a = '1';
        b <= not b;
    end process;

    -- multi-wait process
    p_multi_wait : process is
    begin
        wait on a;
        c <= a;
        wait on b;
        c <= b;
    end process;

    -- wait for process
    p_wait_for : process is
    begin
        d <= not d;
        wait for 5 ns;
    end process;
end architecture;
VHDL_EOF

nvc --std=2008 -a shape_reason1.vhd
NVC_DUMP_ISLANDS=1 nvc --std=2008 -e shape_reason1 >dump.log 2>&1

grep -q 'P_CONST_NOWRITE reason=shape: constant' dump.log
grep -q 'P_WAIT_UNTIL reason=shape: wait until' dump.log
grep -q 'P_MULTI_WAIT reason=shape: multi-wait' dump.log
grep -q 'P_WAIT_FOR reason=shape: wait for' dump.log
