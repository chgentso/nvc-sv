set -xe

# A1: island_check_feedback driven by the written-signal bitmap in the
# RT_ISLAND_ACT header.  Exercises multi-delta comb feedback chains, idle
# feedback branches (skipped processes), disjoint FF+comb slice feedback,
# and Mode A -> Mode B deopt on metavalues.  Must match --rtl-islands=off
# delta-exactly in default, --no-island-fast, and NVC_ISLAND_SPEC=0 modes.

cat >fb_act1.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity fb_dut is
    port (
        clk   : in  std_logic;
        sel   : in  std_logic;
        din_a : in  std_logic_vector(7 downto 0);
        din_b : in  std_logic_vector(7 downto 0);
        dout  : out std_logic_vector(7 downto 0) );
end entity;

architecture rtl of fb_dut is
    signal r_a, r_b : std_logic_vector(7 downto 0) := (others => '0');
    signal f1, f2, f3 : std_logic_vector(7 downto 0) := (others => '0');
    signal g1, g2     : std_logic_vector(7 downto 0) := (others => '0');
    signal mix        : std_logic_vector(7 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r_a <= din_a;
            r_b <= din_b;
            mix(3 downto 0) <= din_a(3 downto 0);
        end if;
    end process;

    -- Branch A: 3-stage comb feedback chain
    p_a1 : process (r_a) is
    begin
        f1 <= std_logic_vector(unsigned(r_a) + 1);
    end process;

    p_a2 : process (f1) is
    begin
        f2 <= f1 xor x"55";
    end process;

    p_a3 : process (f2) is
    begin
        f3 <= f2(6 downto 0) & f2(7);
    end process;

    -- Branch B: independent 2-stage feedback chain (idle when din_b is steady)
    p_b1 : process (r_b) is
    begin
        g1 <= not r_b;
    end process;

    p_b2 : process (g1) is
    begin
        g2 <= g1 xor x"AA";
    end process;

    -- Disjoint slice: upper nibble driven by comb, lower nibble driven by FF
    p_mix : process (f3) is
    begin
        mix(7 downto 4) <= f3(7 downto 4);
    end process;

    p_out : process (sel, f3, g2, mix) is
    begin
        if sel = '1' then
            dout <= f3 xor mix;
        else
            dout <= g2 xor mix;
        end if;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity fb_act1 is
end entity;

architecture tb of fb_act1 is
    signal clk   : std_logic := '0';
    signal sel   : std_logic := '0';
    signal din_a : std_logic_vector(7 downto 0) := x"00";
    signal din_b : std_logic_vector(7 downto 0) := x"00";
    signal dout  : std_logic_vector(7 downto 0);
    signal done  : boolean := false;
begin
    dut : entity work.fb_dut
        port map (clk => clk, sel => sel, din_a => din_a, din_b => din_b, dout => dout);

    p_mon : process (dout) is
    begin
        report "dout=" & to_hstring(dout);
    end process;

    p_stim : process is
    begin
        for i in 0 to 15 loop
            sel <= '1' when (i mod 2 = 0) else '0';
            din_a <= std_logic_vector(to_unsigned(i * 7 + 3, 8));
            if i mod 4 = 0 then
                din_b <= std_logic_vector(to_unsigned(i * 11 + 1, 8));
            end if;
            if i = 9 then
                din_a <= "01UX0101";  -- Trigger Mode A -> Mode B deopt
            end if;
            clk <= '0';
            wait for 5 ns;
            clk <= '1';
            wait for 5 ns;
        end loop;
        done <= true;
        wait;
    end process;
end architecture;
VHDL_EOF

nvc --std=2008 -a fb_act1.vhd -e fb_act1

NVC_RTL_ISLANDS=off nvc --std=2008 -r --ieee-warnings=off fb_act1 >ref.txt 2>&1
nvc --std=2008 -r --ieee-warnings=off fb_act1 >def.txt 2>&1
nvc --std=2008 -r --no-island-fast --ieee-warnings=off fb_act1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r --ieee-warnings=off fb_act1 >nospec.txt 2>&1
NVC_ISLAND_STATS=1 nvc --std=2008 -r --ieee-warnings=off fb_act1 >stats.txt 2>&1

diff -u ref.txt def.txt
diff -u ref.txt nofast.txt
diff -u ref.txt nospec.txt
grep -E '^ISLAND_STATS: feedback: [1-9][0-9]* calls' stats.txt
