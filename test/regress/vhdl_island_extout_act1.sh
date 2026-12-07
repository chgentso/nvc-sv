set -xe

# A2: island_flush_ext_outs driven by the comb written-signal bitmap.
# Exercises an island with multiple independent external combinational
# outputs where only a subset of processes run on each input change, plus
# Mode A -> Mode B deopt.  Must match --rtl-islands=off delta-exactly in
# default, --no-island-fast, and NVC_ISLAND_SPEC=0 modes.

cat >extout_act1.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity extout_dut is
    port (
        clk  : in  std_logic;
        a_in : in  std_logic_vector(7 downto 0);
        b_in : in  std_logic_vector(7 downto 0);
        c_in : in  std_logic_vector(7 downto 0);
        y_a  : out std_logic_vector(7 downto 0);
        y_b  : out std_logic_vector(7 downto 0);
        y_c  : out std_logic_vector(7 downto 0);
        y_ab : out std_logic_vector(7 downto 0);
        y_a1, y_a2, y_a3, y_a4 : out std_logic_vector(7 downto 0);
        y_b1, y_b2, y_b3, y_b4 : out std_logic_vector(7 downto 0);
        y_c1, y_c2, y_c3, y_c4 : out std_logic_vector(7 downto 0) );
end entity;

architecture rtl of extout_dut is
    signal ra, rb, rc : std_logic_vector(7 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            ra <= a_in;
            rb <= b_in;
            rc <= c_in;
        end if;
    end process;

    p_ya : process (ra) is
    begin
        y_a  <= std_logic_vector(unsigned(ra) + 3);
        y_a1 <= ra xor x"11";
        y_a2 <= ra xor x"22";
        y_a3 <= ra xor x"33";
        y_a4 <= ra xor x"44";
    end process;

    p_yb : process (rb) is
    begin
        y_b  <= rb xor x"A5";
        y_b1 <= rb xor x"51";
        y_b2 <= rb xor x"52";
        y_b3 <= rb xor x"53";
        y_b4 <= rb xor x"54";
    end process;

    p_yc : process (rc) is
    begin
        y_c  <= not rc;
        y_c1 <= rc xor x"61";
        y_c2 <= rc xor x"62";
        y_c3 <= rc xor x"63";
        y_c4 <= rc xor x"64";
    end process;

    p_yab : process (ra, rb) is
    begin
        y_ab <= ra xor rb;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity extout_act1 is
end entity;

architecture tb of extout_act1 is
    signal clk, dummy : std_logic := '0';
    signal a_in, b_in, c_in : std_logic_vector(7 downto 0) := x"00";
    signal y_a, y_b, y_c, y_ab : std_logic_vector(7 downto 0);
    signal y_a1, y_a2, y_a3, y_a4 : std_logic_vector(7 downto 0);
    signal y_b1, y_b2, y_b3, y_b4 : std_logic_vector(7 downto 0);
    signal y_c1, y_c2, y_c3, y_c4 : std_logic_vector(7 downto 0);
begin
    dut : entity work.extout_dut
        port map (clk => clk, a_in => a_in, b_in => b_in, c_in => c_in,
                  y_a => y_a, y_b => y_b, y_c => y_c, y_ab => y_ab,
                  y_a1 => y_a1, y_a2 => y_a2, y_a3 => y_a3, y_a4 => y_a4,
                  y_b1 => y_b1, y_b2 => y_b2, y_b3 => y_b3, y_b4 => y_b4,
                  y_c1 => y_c1, y_c2 => y_c2, y_c3 => y_c3, y_c4 => y_c4);

    p_mon : process (y_a, y_b, y_c, y_ab, y_a4, y_b4, y_c4) is
    begin
        report "y=" & to_hstring(y_a) & ":" & to_hstring(y_b) & ":"
             & to_hstring(y_c) & ":" & to_hstring(y_ab) & ":"
             & to_hstring(y_a4) & ":" & to_hstring(y_b4) & ":"
             & to_hstring(y_c4);
    end process;

    p_stim : process is
    begin
        for i in 0 to 19 loop
            a_in <= std_logic_vector(to_unsigned(i * 5 + 1, 8));
            if i mod 3 = 0 then
                b_in <= std_logic_vector(to_unsigned(i * 9 + 2, 8));
            end if;
            if i mod 5 = 0 then
                c_in <= std_logic_vector(to_unsigned(i * 13 + 7, 8));
            end if;
            if i = 11 then
                a_in <= "10UX0110";  -- Trigger Mode A -> Mode B deopt
            end if;
            clk <= '0';
            wait for 5 ns;
            clk <= '1';
            wait for 5 ns;
        end loop;
        wait;
    end process;
end architecture;
VHDL_EOF

nvc --std=2008 -a extout_act1.vhd -e extout_act1

NVC_RTL_ISLANDS=off nvc --std=2008 -r --ieee-warnings=off extout_act1 >ref.txt 2>&1
nvc --std=2008 -r --ieee-warnings=off extout_act1 >def.txt 2>&1
nvc --std=2008 -r --no-island-fast --ieee-warnings=off extout_act1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r --ieee-warnings=off extout_act1 >nospec.txt 2>&1
NVC_ISLAND_STATS=1 nvc --std=2008 -r --ieee-warnings=off extout_act1 >stats.txt 2>&1

diff -u ref.txt def.txt
diff -u ref.txt nofast.txt
diff -u ref.txt nospec.txt
grep -E '^ISLAND_STATS: [1-9][0-9]* islands' stats.txt
