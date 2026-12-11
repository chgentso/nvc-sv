set -xe

# A call to std.env.finish / stop in a clocked process must end the run with
# the default RTL islands exactly as with --rtl-islands=off: the foreign
# subprogram has an empty VHDL body and must not be fused as a no-op.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ISLAND_SPEC

cat >fin.vhd <<'EOF2'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity fin is
  generic (KIND : natural := 0);
end entity;

architecture rtl of fin is
  signal clk : std_logic := '0';
  signal cnt : natural := 0;
begin
  clk <= not clk after 5 ns;

  process (clk) begin
    if rising_edge(clk) then
      cnt <= cnt + 1;
      if cnt = 10 then
        case KIND is
          when 0 => std.env.finish;
          when 1 => std.env.stop;
          when 2 => std.env.finish(3);
          when others => report "boom" severity failure;
        end case;
      end if;
    end if;
  end process;
end architecture;
EOF2

nvc --std=08 -a fin.vhd

for k in 0 1 2 3; do
  for mode in "--rtl-islands=off" "" "--no-island-spec"; do
    nvc --std=08 -e $mode -gKIND=$k fin
    rc=0
    timeout 60 nvc --std=08 -r --stop-time=10us fin >out.txt 2>&1 || rc=$?
    cat out.txt
    if [ -z "$mode" ]; then cp out.txt dflt$k.txt; echo $rc > dflt$k.rc; fi
    if [ "$mode" = "--rtl-islands=off" ]; then
      cp out.txt off$k.txt; echo $rc > off$k.rc
    fi
    grep -q "FINISH called\|STOP called\|boom" out.txt
    grep -q "105ns" out.txt
  done
  diff off$k.txt dflt$k.txt
  diff off$k.rc dflt$k.rc
done
