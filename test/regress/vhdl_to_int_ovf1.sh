set -xe

# F4: to_integer overflow must report a clean error (never crash on NULL ctx)
# in both VHDL-2008 (40-bit signed) and VHDL-2019 (64-bit MSB-set unsigned).

cat > ovf_s40.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity ovf_s40 is end entity;
architecture test of ovf_s40 is
begin
   process
      variable s : signed(39 downto 0) := x"1000000000";
      variable n : integer;
   begin
      n := to_integer(s);
      report integer'image(n);
      wait;
   end process;
end architecture;
EOF

nvc --std=2008 -a ovf_s40.vhd -e ovf_s40
if nvc --std=2008 -r ovf_s40 > s40.out 2>&1; then
   cat s40.out
   echo "FAIL: expected signed 40-bit overflow error"
   exit 1
fi
grep -qi 'cannot be represented as' s40.out

cat > ovf_u64.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
entity ovf_u64 is end entity;
architecture test of ovf_u64 is
begin
   process
      variable u : unsigned(63 downto 0) := x"8000000000000000";
      variable n : natural;
   begin
      n := to_integer(u);
      report integer'image(n);
      wait;
   end process;
end architecture;
EOF

nvc --std=2019 -a ovf_u64.vhd -e ovf_u64
if nvc --std=2019 -r ovf_u64 > u64.out 2>&1; then
   cat u64.out
   echo "FAIL: expected unsigned 64-bit MSB overflow error in VHDL-2019"
   exit 1
fi
grep -qi 'cannot be represented as' u64.out
