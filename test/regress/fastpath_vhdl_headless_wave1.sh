#!/bin/sh
set -xe

# Regression test: headless --vhdl-engine=core lowering vs --wave parity.
# Ensures headless (no --wave) path ACTUALLY lowers U_DUT to svcore and
# produces bit-exact output vs --vhdl-engine=off and --wave (FST) at T=1/T=4.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_VHDL_ENGINE NVC_VHDL_CORE_DUMP NVC_SIM_THREADS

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

mkdir -p d_off d_core
(cd d_off
 nvc --std=2008 -a ../headless_core.vhd
 nvc --std=2008 --vhdl-engine=off -e hl_tb
 nvc --std=2008 -r hl_tb 2>&1 | grep -v '^\*\* Debug:' > ../hl_off.log
)
(cd d_core
 nvc --std=2008 -a ../headless_core.vhd
 NVC_VHDL_CORE_DUMP=1 nvc --std=2008 --vhdl-engine=core -e hl_tb > ../hl_elab.log 2>&1
 nvc --std=2008 -r --threads=1 hl_tb 2>&1 | grep -v '^\*\* Debug:' > ../hl_core1.log
 nvc --std=2008 -r --threads=4 hl_tb 2>&1 | grep -v '^\*\* Debug:' > ../hl_core4.log
 nvc --std=2008 -r --threads=4 --wave=../hl.fst --format=fst hl_tb 2>&1 | grep -v '^\*\* Debug:' > ../hl_wave.log
)

grep -q 'VHDL-CORE: lowered .*U_DUT' hl_elab.log
diff -u hl_off.log hl_core1.log
diff -u hl_off.log hl_core4.log
diff -u hl_off.log hl_wave.log
test -s hl.fst
