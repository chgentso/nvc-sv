set -xe

# --status-file=PATH: periodic JSON status from background thread,
# end states (normal, stop_time, finish, fatal, interrupted),
# SV fast/auto engines, unwritable path warning, and no file when omitted.

which nvc

cat > tb_vhdl.vhd <<'EOF'
entity tb_vhdl is
end entity;

architecture rtl of tb_vhdl is
   signal s : integer := 0;
begin
   process
   begin
      for i in 1 to 10 loop
         s <= i;
         wait for 10 ns;
      end loop;
      wait;
   end process;
end architecture;
EOF

cat > tb_fail.vhd <<'EOF'
entity tb_fail is
end entity;

architecture rtl of tb_fail is
begin
   process
   begin
      wait for 20 ns;
      report "boom" severity failure;
   end process;
end architecture;
EOF

cat > tb_live.vhd <<'EOF'
entity tb_live is
end entity;

architecture rtl of tb_live is
   signal clk : bit := '0';
   signal cnt : integer := 0;
begin
   clk <= not clk after 50 ns;
   process(clk)
   begin
      if clk = '1' then
         cnt <= (cnt + 1) mod 1000000;
      end if;
   end process;
end architecture;
EOF

cat > tb_sv.sv <<'EOF'
`timescale 1ns/1ps
module tb_sv;
   reg clk = 0;
   reg [7:0] cnt = 0;
   always #5 clk = ~clk;
   always @(posedge clk) cnt <= cnt + 1;
   initial begin
      #250;
      if (cnt == 0) $fatal(1, "counter did not advance");
      $finish;
   end
endmodule
EOF

# 1. Without --status-file: no file created
nvc -a tb_vhdl.vhd -e tb_vhdl -r tb_vhdl
test ! -e normal.json

# 2. Normal end
nvc -r --status-file=normal.json tb_vhdl
python3 - <<'PY'
import json
d = json.load(open("normal.json"))
assert d["v"] == 1
assert d["phase"] == "run"
assert d["state"] == "done"
assert d["exit"] == 0
assert d["reason"] == "normal"
assert d["stop_fs"] is None
assert d["now_fs"] == 100_000_000, d
assert isinstance(d["wall_ms"], int) and d["wall_ms"] >= 0
PY

# 3. Stop time reached
nvc -r --stop-time=45ns --status-file=stoptime.json tb_vhdl
python3 - <<'PY'
import json
d = json.load(open("stoptime.json"))
assert d["state"] == "done", d
assert d["exit"] == 0, d
assert d["reason"] == "stop_time", d
assert d["stop_fs"] == 45_000_000, d
assert d["now_fs"] <= 45_000_000 and d["now_fs"] > 0, d
PY

# 4. Fatal error / report failure
nvc -a tb_fail.vhd -e tb_fail
if nvc -r --status-file=fatal.json tb_fail; then
   echo "expected failure exit" >&2
   exit 1
fi
python3 - <<'PY'
import json
d = json.load(open("fatal.json"))
assert d["state"] == "done", d
assert d["exit"] != 0, d
assert d["reason"] == "fatal", d
assert d["now_fs"] == 20_000_000, d
PY

# 5. SystemVerilog with --sv-engine=fast and --sv-engine=auto ($finish)
for eng in fast auto; do
   nvc --sv-engine=$eng -a tb_sv.sv -e tb_sv -r --status-file=sv_$eng.json tb_sv
   python3 - sv_$eng.json <<'PY'
import json, sys
d = json.load(open(sys.argv[1]))
assert d["state"] == "done", d
assert d["exit"] == 0, d
assert d["reason"] == "finish", d
assert d["now_fs"] == 250_000_000, d
PY
done

# 5b. Mixed VHDL + Verilog
cat > sv_leaf.sv <<'EOF'
`timescale 1ns/1ps
module sv_leaf(input logic a, output logic b);
   assign b = ~a;
endmodule
EOF

cat > tb_mixed.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity tb_mixed is
end entity;

architecture rtl of tb_mixed is
   component sv_leaf is
      port (a : in std_logic; b : out std_logic);
   end component;
   signal a, b : std_logic := '0';
begin
   u : sv_leaf port map (a => a, b => b);
   process
   begin
      wait for 30 ns;
      a <= '1';
      wait for 30 ns;
      wait;
   end process;
end architecture;
EOF

nvc -a sv_leaf.sv tb_mixed.vhd -e tb_mixed -r --status-file=mixed.json tb_mixed
python3 - <<'PY'
import json
d = json.load(open("mixed.json"))
assert d["state"] == "done", d
assert d["exit"] == 0, d
assert d["now_fs"] == 60_000_000, d
PY

# 6. Unwritable path: warns once, simulation still succeeds
nvc -r --status-file=no_such_dir/status.json tb_vhdl 2> warn.txt
test $(grep -c 'cannot write status file' warn.txt) -eq 1

# 7. Live periodic updates (growing now_fs) + SIGINT -> stopped
nvc -a tb_live.vhd -e tb_live
python3 - <<'PY'
import json, os, signal, subprocess, time

p = subprocess.Popen(
    ["nvc", "-r", "--stop-time=100sec", "--status-file=live.json", "tb_live"],
    stdout=subprocess.PIPE, stderr=subprocess.PIPE,
)
seen = []
deadline = time.monotonic() + 6.0
while time.monotonic() < deadline:
    if p.poll() is not None:
        break
    try:
        with open("live.json") as f:
            raw = f.read()
        if raw.strip():
            d = json.loads(raw)
            assert d["v"] == 1 and d["phase"] == "run", d
            assert d["stop_fs"] == 100_000_000_000_000_000, d
            if d["state"] == "running" and d["now_fs"] > 0:
                if not seen or d["now_fs"] != seen[-1]:
                    seen.append(d["now_fs"])
                if len(seen) >= 2:
                    break
    except FileNotFoundError:
        pass
    time.sleep(0.05)

assert len(seen) >= 2 and seen[-1] > seen[0], f"expected growing now_fs ticks, got {seen}"

p.send_signal(signal.SIGINT)
p.communicate(timeout=5)
d = json.load(open("live.json"))
assert d["state"] == "stopped", d
assert d["reason"] == "interrupted", d
assert d["now_fs"] >= seen[-1], d
assert not os.path.exists("live.json.tmp")
PY
