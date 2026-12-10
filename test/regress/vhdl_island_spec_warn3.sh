set -xe

# A combinational signal in a feedback loop that is read by a may-warn process
# is copied at island entry into an 8-byte-aligned TLAB buffer
# (vi_emit_entry_shadow).  The report guard (vi_emit_guard_cmp) compares whole
# Mode B signals in 64-bit words (ALIGN_UP(bytes, 8)), so when the signal's
# byte width is not a multiple of 8 (e.g. 7 bytes) and vi_emit_entry_shadow
# only copies the unaligned byte count, the tail padding byte in the TLAB copy
# is uninitialised.  When a speculative Mode A deopt sets ACT_ALL=1 (or when
# the guard re-checks the signal after the TLAB contents change), the stale
# tail byte causes a false event and a spurious IEEE metavalue warning.

cat >swarn3.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity swarn3_tb is
end entity;

architecture test of swarn3_tb is
    signal clk  : std_logic := '0';
    signal tick : unsigned(3 downto 0) := (others => '0');
    signal u6   : unsigned(5 downto 0);              -- stays 'U' / 'X'
    signal s12  : unsigned(6 downto 0) := "1101111"; -- 7 bytes (1 pad byte)
    signal s13  : unsigned(6 downto 0) := "0101010";
    signal s14  : std_logic := '0';
    signal y    : unsigned(6 downto 0);
    signal z    : unsigned(7 downto 0);
begin
    clk <= not clk after 5 ns when now < 60 ns;

    -- Clocked FF in the same island: toggles an unrelated signal and drives
    -- u6 from 'U' to 'X' on the first rising edge
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            tick <= tick + 1;
            u6   <= u6 + "000001";
        end if;
    end process;

    -- Combinational feedback loop on 7-byte s12 so vi_emit_entry_shadow
    -- copies s12 at island entry into a TLAB buffer
    a_loop1 : s12(6 downto 1) <= (u6 nor resize(s13, 6)) when s14 = '1'
                                 else (u6 nor "000000");
    a_loop0 : s12(0) <= '0';
    a_back  : s14 <= not (not s12(1));
    a_side  : s13 <= resize(tick, 7) when tick(0) = '1' else "0101010";

    -- May-warn process sensitive to 7-byte s12; after delta 0..2 s12 stays
    -- "XXXXXX0" so this process must not warn again on later clocks
    a_warn : y <= (s12 + "0000001") when (resize(s12, 8) < "10101010")
                  else "0010101";

    -- Extra Mode B arithmetic to dirty TLAB bytes between calls
    a_work : z <= resize(tick, 8) + resize(s13, 8);

    mon : process (y, z) is
    begin
        report "y=" & to_string(y) & " z=" & to_string(z);
    end process;
end architecture;
VHDL_EOF

unset NVC_ISLAND_SPEC NVC_ISLAND_SPEC_FORCE NVC_ISLAND_SPEC_STATS
unset NVC_ISLAND_SPEC_STRESS NVC_ISLAND_SPEC_RT NVC_ISLAND_ACT

nvc --std=2008 --work=w_off -a swarn3.vhd
nvc --std=2008 --work=w_off --rtl-islands=off -e swarn3_tb -r 2>&1 \
    | grep -v '^\*\* Debug' > off.log

NVC_ISLAND_SPEC=1 nvc --std=2008 --work=w_s -a swarn3.vhd
NVC_ISLAND_SPEC=1 nvc --std=2008 --work=w_s --rtl-islands=hier -e swarn3_tb
nvc --std=2008 --work=w_s -r swarn3_tb 2>&1 | grep -v '^\*\* Debug' > s.log
NVC_ISLAND_ACT=0 nvc --std=2008 --work=w_s -r swarn3_tb 2>&1 \
    | grep -v '^\*\* Debug' > noact.log
for n in 1 2 3; do
    NVC_ISLAND_SPEC_STRESS=$n nvc --std=2008 --work=w_s -r swarn3_tb 2>&1 \
        | grep -v '^\*\* Debug' > st$n.log
done
for m in s noact st1 st2 st3; do
    diff -u off.log $m.log
done
