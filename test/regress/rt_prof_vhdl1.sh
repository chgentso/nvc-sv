set -xe

cat > prof_vhdl_top.vhd << 'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity prof_vhdl_top is
end entity;

architecture rtl of prof_vhdl_top is
   signal clk  : std_logic := '0';
   signal acc  : unsigned(31 downto 0) := (others => '0');
   signal done : boolean := false;
begin
   p_clk: process
   begin
      while not done loop
         clk <= '0';
         wait for 5 ns;
         clk <= '1';
         wait for 5 ns;
      end loop;
      wait;
   end process;

   p_work: process(clk)
      variable v : unsigned(31 downto 0) := x"12345678";
   begin
      if rising_edge(clk) then
         for i in 0 to 127 loop
            v := (v sll 1) xor (v srl 3) xor to_unsigned(i, 32);
         end loop;
         acc <= acc + v;
         if acc(15 downto 0) = x"ffff" and v(0) = '1' then
            null;
         end if;
      end if;
   end process;

   p_stop: process
   begin
      for c in 1 to 20000 loop
         wait until rising_edge(clk);
      end loop;
      assert acc /= x"00000000" report "unexpected zero" severity failure;
      done <= true;
      wait;
   end process;
end architecture;
EOF

nvc --std=2008 -a prof_vhdl_top.vhd -e prof_vhdl_top

# 1. Default text report to stderr
nvc -r --profile prof_vhdl_top > out.txt 2> prof_text.err
grep -q "==== nvc --profile ====" prof_text.err
grep -qi "PROF_VHDL_TOP" prof_text.err

# 2. JSON output
nvc -r --profile=prof.json prof_vhdl_top > out_json.txt 2> err_json.txt
test -s prof.json
grep -q '"hotspots"' prof.json
grep -qi 'PROF_VHDL_TOP' prof.json
if command -v python3 >/dev/null 2>&1; then
   python3 -c '
import json, sys
d = json.load(open("prof.json"))
assert d["sample_hz"] == 1000, d
assert d["total_samples"] > 0, d
assert len(d["hotspots"]) > 0, d
assert any("PROF_VHDL_TOP" in h["name"].upper() for h in d["hotspots"]), d["hotspots"][:10]
'
fi

# 3. Folded flamegraph output
nvc -r --profile=prof.folded prof_vhdl_top > out_fold.txt 2> err_fold.txt
test -s prof.folded
grep -qi 'PROF_VHDL_TOP' prof.folded

# 4. MT profile summary integration
NVC_MT_PROFILE=1 nvc -r --profile prof_vhdl_top > out_mt.txt 2> err_mt.txt
grep -q "mt-phase:" err_mt.txt
