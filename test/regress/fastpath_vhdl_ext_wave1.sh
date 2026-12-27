#!/bin/sh
set -xe

# Regression & stress test for VHDL external names (read + force/release)
# and headless vs --wave parity on vhdl-svcore:
# 1. Pure VHDL hierarchy with external-name read + force/release on interior signal.
# 2. Pure VHDL DUT (no external name) verifying headless --vhdl-engine=core
#    ACTUALLY lowers to svcore and matches --vhdl-engine=off and --wave bit-for-bit.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP NVC_SIM_THREADS

# Part 1: VHDL external name read + force/release on interior signal
cat > ext_force.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity ext_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of ext_dut is
  signal r_acc : unsigned(7 downto 0) := x"10";
  signal mid   : std_logic_vector(7 downto 0);
begin
  mid <= std_logic_vector(r_acc) xor din;
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        r_acc <= x"10";
      else
        r_acc <= unsigned(mid) + 3;
      end if;
    end if;
  end process;
  dout <= std_logic_vector(unsigned(mid) + 1);
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity ext_force_tb is end entity;

architecture sim of ext_force_tb is
  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal din  : std_logic_vector(7 downto 0) := x"05";
  signal dout : std_logic_vector(7 downto 0);
begin
  u_dut : entity work.ext_dut port map (clk => clk, rst => rst, din => din, dout => dout);

  stim : process is
    alias ext_mid is << signal .ext_force_tb.u_dut.mid : std_logic_vector(7 downto 0) >>;
  begin
    wait for 5 ns; clk <= '1'; wait for 5 ns; clk <= '0';
    rst <= '0'; din <= x"07";
    wait for 5 ns; clk <= '1'; wait for 5 ns; clk <= '0';
    report "S0 dout=" & to_hstring(dout) & " mid=" & to_hstring(ext_mid);

    ext_mid <= force x"AA";
    wait for 1 ns;
    report "S1_FORCE dout=" & to_hstring(dout) & " mid=" & to_hstring(ext_mid);
    wait for 4 ns; clk <= '1'; wait for 5 ns; clk <= '0';
    report "S2_CLK dout=" & to_hstring(dout) & " mid=" & to_hstring(ext_mid);

    ext_mid <= release;
    wait for 1 ns;
    report "S3_REL dout=" & to_hstring(dout) & " mid=" & to_hstring(ext_mid);
    wait for 4 ns; clk <= '1'; wait for 5 ns; clk <= '0';
    report "S4_END dout=" & to_hstring(dout) & " mid=" & to_hstring(ext_mid);
    wait;
  end process;
end architecture;
EOF

nvc --std=2008 --work=w_ext -a ext_force.vhd
nvc --std=2008 --work=w_ext --vhdl-engine=off -e ext_force_tb
nvc --std=2008 --work=w_ext -r ext_force_tb 2>&1 | grep -v '^\*\* Debug:' > ext_off.log

nvc --std=2008 --work=w_ext --vhdl-engine=core -e ext_force_tb
nvc --std=2008 --work=w_ext -r --threads=1 ext_force_tb 2>&1 | grep -v '^\*\* Debug:' > ext_core1.log
nvc --std=2008 --work=w_ext -r --threads=4 ext_force_tb 2>&1 | grep -v '^\*\* Debug:' > ext_core4.log
nvc --std=2008 --work=w_ext -r --threads=4 --wave=ext.fst --format=fst ext_force_tb 2>&1 | grep -v '^\*\* Debug:' > ext_wave.log

diff -u ext_off.log ext_core1.log
diff -u ext_off.log ext_core4.log
diff -u ext_off.log ext_wave.log
grep -q 'S1_FORCE dout=AB mid=AA' ext_off.log
test -s ext.fst

# Part 2: Headless vhdl-svcore lowering vs --wave parity (ensures headless
# path actually lowers U_DUT to svcore and matches --vhdl-engine=off & --wave)
cat > headless_core.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity hl_dut is
  port (
    clk  : in  std_logic;
    rst  : in  std_logic;
    din  : in  std_logic_vector(15 downto 0);
    dout : out std_logic_vector(15 downto 0)
  );
end entity;

architecture rtl of hl_dut is
  signal a, b, c : unsigned(15 downto 0) := (others => '0');
begin
  process (clk) is
  begin
    if rising_edge(clk) then
      if rst = '1' then
        a <= x"1234";
        b <= x"5678";
        c <= x"9abc";
      else
        a <= (a rol 3) xor unsigned(din);
        b <= b + a;
        c <= c xor (b ror 2);
      end if;
    end if;
  end process;
  dout <= std_logic_vector(a xor b xor c);
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity hl_tb is end entity;

architecture sim of hl_tb is
  signal clk  : std_logic := '0';
  signal rst  : std_logic := '1';
  signal din  : std_logic_vector(15 downto 0) := (others => '0');
  signal dout : std_logic_vector(15 downto 0);
begin
  u_dut : entity work.hl_dut port map (clk => clk, rst => rst, din => din, dout => dout);
  stim : process is
  begin
    for i in 0 to 25 loop
      if i = 2 then rst <= '0'; end if;
      din <= std_logic_vector(to_unsigned((i * 257 + 19) mod 65536, 16));
      wait for 5 ns; clk <= '1';
      wait for 5 ns; clk <= '0';
      if (i mod 5) = 0 then
        report "CYC " & integer'image(i) & " dout=" & to_hstring(dout);
      end if;
    end loop;
    wait;
  end process;
end architecture;
EOF

nvc --std=2008 --work=w_hl -a headless_core.vhd
nvc --std=2008 --work=w_hl --vhdl-engine=off -e hl_tb
nvc --std=2008 --work=w_hl -r hl_tb 2>&1 | grep -v '^\*\* Debug:' > hl_off.log

# Headless --vhdl-engine=core MUST lower U_DUT
NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --work=w_hl --vhdl-engine=core -e hl_tb > hl_elab.log 2>&1
grep -q 'VHDL-CORE: lowered .*U_DUT' hl_elab.log

nvc --std=2008 --work=w_hl -r --threads=1 hl_tb 2>&1 | grep -v '^\*\* Debug:' > hl_core1.log
nvc --std=2008 --work=w_hl -r --threads=4 hl_tb 2>&1 | grep -v '^\*\* Debug:' > hl_core4.log
nvc --std=2008 --work=w_hl -r --threads=4 --wave=hl.fst --format=fst hl_tb 2>&1 | grep -v '^\*\* Debug:' > hl_wave.log

diff -u hl_off.log hl_core1.log
diff -u hl_off.log hl_core4.log
diff -u hl_off.log hl_wave.log
test -s hl.fst
