set -xe

# A4: per-domain specialized VHDL FF commit (RT_VHDL_FF_TWO_STATE_1W and
# RT_VHDL_FF_STD_LOGIC9, with inline 1/2/4/8/16/32/64-byte compare-copy).
# Exercises both Mode A (two-state 1-word) and Mode B (std_logic9 across
# widths 1, 2, 4, 8, 16, 32, 64, and 5) plus Mode A -> Mode B deopt.
# Must match --rtl-islands=off delta-exactly in default, --no-island-fast,
# and NVC_ISLAND_SPEC=0 modes.

cat >ff_commit1.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ff_dut is
    port (
        clk  : in  std_logic;
        d1   : in  std_logic;
        d2   : in  std_logic_vector(1 downto 0);
        d4   : in  std_logic_vector(3 downto 0);
        d5   : in  std_logic_vector(4 downto 0);
        d8   : in  std_logic_vector(7 downto 0);
        d16  : in  std_logic_vector(15 downto 0);
        d32  : in  std_logic_vector(31 downto 0);
        d64  : in  std_logic_vector(63 downto 0);
        qout : out std_logic_vector(63 downto 0) );
end entity;

architecture rtl of ff_dut is
    signal r1  : std_logic := '0';
    signal r2  : std_logic_vector(1 downto 0) := (others => '0');
    signal r4  : std_logic_vector(3 downto 0) := (others => '0');
    signal r5  : std_logic_vector(4 downto 0) := (others => '0');
    signal r8  : std_logic_vector(7 downto 0) := (others => '0');
    signal r16 : std_logic_vector(15 downto 0) := (others => '0');
    signal r32 : std_logic_vector(31 downto 0) := (others => '0');
    signal r64 : std_logic_vector(63 downto 0) := (others => '0');
begin
    p_ff : process (clk) is
    begin
        if rising_edge(clk) then
            r1  <= d1;
            r2  <= d2;
            r4  <= d4;
            r5  <= d5;
            r8  <= d8;
            r16 <= d16;
            r32 <= d32;
            r64 <= d64;
        end if;
    end process;

    p_comb : process (r1, r2, r4, r5, r8, r16, r32, r64) is
        variable v : std_logic_vector(63 downto 0);
    begin
        v := r64;
        v(31 downto 0) := v(31 downto 0) xor r32;
        v(15 downto 0) := v(15 downto 0) xor r16;
        v(7 downto 0)  := v(7 downto 0)  xor r8;
        v(4 downto 0)  := v(4 downto 0)  xor r5;
        v(3 downto 0)  := v(3 downto 0)  xor r4;
        v(1 downto 0)  := v(1 downto 0)  xor r2;
        v(0)           := v(0)           xor r1;
        qout <= v;
    end process;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ff_commit1 is
end entity;

architecture tb of ff_commit1 is
    signal clk  : std_logic := '0';
    signal d1   : std_logic := '0';
    signal d2   : std_logic_vector(1 downto 0) := (others => '0');
    signal d4   : std_logic_vector(3 downto 0) := (others => '0');
    signal d5   : std_logic_vector(4 downto 0) := (others => '0');
    signal d8   : std_logic_vector(7 downto 0) := (others => '0');
    signal d16  : std_logic_vector(15 downto 0) := (others => '0');
    signal d32  : std_logic_vector(31 downto 0) := (others => '0');
    signal d64  : std_logic_vector(63 downto 0) := (others => '0');
    signal qout : std_logic_vector(63 downto 0);
begin
    dut : entity work.ff_dut
        port map (clk => clk, d1 => d1, d2 => d2, d4 => d4, d5 => d5,
                  d8 => d8, d16 => d16, d32 => d32, d64 => d64, qout => qout);

    p_mon : process (qout) is
    begin
        report "q=" & to_hstring(qout);
    end process;

    p_stim : process is
    begin
        for i in 0 to 15 loop
            if i mod 2 = 0 then d1  <= not d1; end if;
            if i mod 3 = 0 then d2  <= std_logic_vector(to_unsigned(i, 2)); end if;
            if i mod 2 = 1 then d4  <= std_logic_vector(to_unsigned(i * 3, 4)); end if;
            if i mod 4 = 0 then d5  <= std_logic_vector(to_unsigned(i * 5, 5)); end if;
            d8  <= std_logic_vector(to_unsigned(i * 17, 8));
            d16 <= std_logic_vector(to_unsigned(i * 257, 16));
            d32 <= std_logic_vector(to_unsigned(i * 65537, 32));
            d64 <= std_logic_vector(to_unsigned(i * 65537, 32))
                 & std_logic_vector(to_unsigned(i * 131071, 32));
            if i = 10 then
                d8 <= "01UX1010";  -- Trigger Mode A -> Mode B deopt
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

nvc --std=2008 -a ff_commit1.vhd -e ff_commit1

NVC_RTL_ISLANDS=off nvc --std=2008 -r --ieee-warnings=off ff_commit1 >ref.txt 2>&1
nvc --std=2008 -r --ieee-warnings=off ff_commit1 >def.txt 2>&1
nvc --std=2008 -r --no-island-fast --ieee-warnings=off ff_commit1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --std=2008 -r --ieee-warnings=off ff_commit1 >nospec.txt 2>&1

diff -u ref.txt def.txt
diff -u ref.txt nofast.txt
diff -u ref.txt nospec.txt
