set -xe

# B1: constant/init-only processes (`s <= C; wait;`) fused as init-only comb
# processes of the island.  Verifies:
# - write takes effect at time 0, delta 1 (event only when initial value differs)
# - disjoint-slice co-writers with a constant process pass pairwise-disjoint rule
# - delta-exact match against --rtl-islands=off in default, --no-island-fast,
#   and NVC_ISLAND_SPEC=0 modes.

cat >const_proc1.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity const_dut is
    generic (
        G_SEL : integer := 1
    );
    port (
        clk  : in  std_logic;
        din  : in  std_logic_vector(3 downto 0);
        dout : out std_logic_vector(7 downto 0);
        c_ne : out std_logic_vector(3 downto 0);
        c_eq : out std_logic_vector(3 downto 0)
    );
end entity;

architecture rtl of const_dut is
    signal reg_lo : std_logic_vector(3 downto 0) := x"0";
    signal mix    : std_logic_vector(7 downto 0) := x"00";
    signal k_ne   : std_logic_vector(3 downto 0) := x"0";
    signal k_eq   : std_logic_vector(3 downto 0) := x"5";
    signal k_fold : std_logic_vector(3 downto 0) := x"0";
begin
    -- Constant processes: init differs vs init equals vs generic-folded
    k_ne <= x"A";
    k_eq <= x"5";
    k_fold <= x"3" when G_SEL = 1 else x"C";

    -- Disjoint-slice constant co-writer on upper nibble of mix
    p_const_hi : process is
    begin
        mix(7 downto 4) <= x"9";
        wait;
    end process;

    -- Active FF driving reg_lo
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            reg_lo <= din;
        end if;
    end process;

    -- Active comb driving lower nibble of mix (disjoint from p_const_hi)
    p_comb_lo : process (reg_lo, k_fold) is
    begin
        mix(3 downto 0) <= reg_lo xor k_fold;
    end process;

    -- Output comb reading mix and constant-driven signals
    p_out : process (mix, k_ne, k_eq) is
    begin
        dout <= mix xor (k_ne & k_eq);
        c_ne <= k_ne;
        c_eq <= k_eq;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity const_proc1 is
end entity;

architecture tb of const_proc1 is
    signal clk  : std_logic := '0';
    signal din  : std_logic_vector(3 downto 0) := x"0";
    signal dout : std_logic_vector(7 downto 0);
    signal c_ne : std_logic_vector(3 downto 0);
    signal c_eq : std_logic_vector(3 downto 0);
    signal done : boolean := false;
begin
    dut : entity work.const_dut
        port map (clk => clk, din => din, dout => dout, c_ne => c_ne, c_eq => c_eq);

    p_mon : process (dout, c_ne, c_eq) is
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
            & " dout=" & to_hstring(dout)
            & " ne=" & to_hstring(c_ne)
            & " eq=" & to_hstring(c_eq);
    end process;

    p_stim : process is
    begin
        for i in 1 to 6 loop
            wait for 5 ns;
            din <= std_logic_vector(to_unsigned(i * 3, 4));
            clk <= '1';
            wait for 5 ns;
            clk <= '0';
        end loop;
        wait for 5 ns;
        done <= true;
        wait;
    end process;
end architecture;
VHDL_EOF

nvc --std=2008 -a const_proc1.vhd
NVC_DUMP_ISLANDS=1 nvc --std=2008 -e const_proc1 >dump.log 2>&1

# Disjoint-slice constant co-writer p_const_hi + p_ff + p_comb_lo + p_out fuse
# (4/7); the 3 sole-driver constant processes (k_ne, k_eq, k_fold) are pruned
# because they never wake after delta 0 and unblock no co-writer.
grep -q 'VHDL_ISLAND_ELAB: WORK.CONST_PROC1.DUT islands=1 fused_procs=4/7' dump.log
[ "$(grep -c 'reason=prune: init-only sole driver' dump.log)" -eq 3 ]

NVC_RTL_ISLANDS=off nvc --std=2008 -r const_proc1 >ref.log 2>&1
nvc --std=2008 -r const_proc1 >def.log 2>&1
nvc --std=2008 -r --no-island-fast const_proc1 >nofast.log 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r const_proc1 >nospec.log 2>&1

diff -u ref.log def.log
diff -u ref.log nofast.log
diff -u ref.log nospec.log
