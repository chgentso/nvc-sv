set -xe

# RT8-5: explicit --2state=off or NVC_2STATE=off at run time must not inherit
# meta->two_state from elaboration
cat > rt85.sv <<'EOF'
module rt85;
  logic q;
  initial begin
    q = 1'b1;
    $display("rt85 q=%b", q);
    $finish;
  end
endmodule
EOF
nvc --work=w_rt85 -a rt85.sv -e --sv-engine=core --2state=all rt85
nvc --work=w_rt85 --2state=off -r --stats rt85 > rt85_cli.out 2>&1
grep -q "two-state mode differs (elaborated with --2state=all, run with --2state=off)" rt85_cli.out
rm -f w_rt85/*.elab.mir.v*
NVC_2STATE=off nvc --work=w_rt85 -r --stats rt85 > rt85_env.out 2>&1
grep -q "two-state mode differs (elaborated with --2state=all, run with --2state=off)" rt85_env.out

# RT3-1: malformed SDF qstring must produce a clean error, not crash
cat > rt31_dut.sv <<'EOF'
module rt31_dut(input a, output b);
  assign b = a;
endmodule
EOF
cat > rt31_bad.sdf <<'EOF'
(DELAYFILE
  (SDFVERSION 3.0)
  (DESIGN "rt31_dut")
)
EOF
nvc --work=w_rt31 -a rt31_dut.sv
set +e
nvc --work=w_rt31 -e --sdf=rt31_bad.sdf rt31_dut > rt31.out 2>&1
rc=$?
set -e
test "$rc" -ne 0
test "$rc" -lt 128

# RT3-3 + RT3-4: SDF ternary COND must not truncate and mis-annotate if (a);
# >128-token COND must not truncate at 128 tokens and mis-match
cat > rt33_dut.sv <<'EOF'
module rt33_dut(input a, input b, input c, input x, output reg y);
  always @(*) y = x;
  specify
    if (a) (x => y) = (1, 1);
  endspecify
endmodule
module rt33_tb;
  reg a, b, c, x;
  wire y;
  rt33_dut u(.a(a), .b(b), .c(c), .x(x), .y(y));
  initial begin
    a = 1; b = 1; c = 0; x = 0;
    #5 x = 1;
    #2;
    $display("rt33 t2 y=%b", y);
    #10;
    $display("rt33 t12 y=%b", y);
    $finish;
  end
endmodule
EOF
{
  printf '(DELAYFILE\n'
  printf '  (SDFVERSION "3.0")\n'
  printf '  (TIMESCALE 1ns)\n'
  printf '  (CELL (CELLTYPE "rt33_dut") (INSTANCE u)\n'
  printf '    (DELAY (ABSOLUTE\n'
  printf '      (COND a ? b : c (IOPATH x y (9:9:9) (9:9:9)))\n'
  # >128 tokens: a && a && ... (65 pairs = 195 tokens) ending in && c (false)
  printf '      (COND '
  for i in $(seq 1 65); do
    printf 'a && '
  done
  printf 'c (IOPATH x y (9:9:9) (9:9:9)))\n'
  printf '    ))\n'
  printf '  )\n'
  printf ')\n'
} > rt33.sdf
nvc --work=w_rt33 -a rt33_dut.sv -e --sdf=rt33.sdf rt33_tb
nvc --work=w_rt33 -r rt33_tb > rt33.out 2>&1
grep -q "rt33 t2 y=1" rt33.out
grep -q "rt33 t12 y=1" rt33.out

# RT2-2: VHDL external name referencing a sliced SV port must emit sorry, not
# bind to offset 0
cat > rt22_sv.sv <<'EOF'
module rt22_sub(input logic [1:0] a);
endmodule
module rt22_top;
  logic [3:0] bus = 4'b0101;
  rt22_sub u(.a(bus[2:1]));
endmodule
EOF
cat > rt22_vhdl.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity rt22_vhdl is
end entity;
architecture rtl of rt22_vhdl is
  component rt22_top is
  end component;
begin
  dut : rt22_top;
  process
    alias a_ext is <<signal .rt22_vhdl.dut.u.a : std_logic_vector(1 downto 0)>>;
  begin
    wait for 1 ns;
    report "a=" & to_hstring(a_ext);
    wait;
  end process;
end architecture;
EOF
nvc --work=w_rt22 -a rt22_sv.sv
nvc --work=w_rt22 --std=2008 -a rt22_vhdl.vhd -e rt22_vhdl
set +e
nvc --work=w_rt22 -r rt22_vhdl > rt22.out 2>&1
rc=$?
set -e
test "$rc" -ne 0
test "$rc" -lt 128
grep -qi "sorry.*offset" rt22.out

# RT2-1 / RT7-1: VHDL <= assignment through mixed external name updates SV var;
# force/release continues to work
cat > rt21_sv.sv <<'EOF'
module rt21_sv;
  logic s = 1'b0;
  always @(s)
    $display("rt21 sv s=%b t=%0t", s, $time);
endmodule
EOF
cat > rt21_vhdl.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity rt21_vhdl is
end entity;
architecture rtl of rt21_vhdl is
  component rt21_sv is
  end component;
begin
  dut : rt21_sv;
  process
    alias s_ext is <<signal .rt21_vhdl.dut.s : std_logic>>;
  begin
    wait for 5 ns;
    s_ext <= '1';
    wait for 5 ns;
    s_ext <= force '0';
    wait for 5 ns;
    s_ext <= release;
    wait for 5 ns;
    s_ext <= '1';
    wait for 5 ns;
    report "rt21 vhdl s=" & std_logic'image(s_ext);
    wait;
  end process;
end architecture;
EOF
nvc --work=w_rt21 -a rt21_sv.sv
nvc --work=w_rt21 --std=2008 -a rt21_vhdl.vhd -e rt21_vhdl
nvc --work=w_rt21 -r rt21_vhdl > rt21.out 2>&1
grep -q "rt21 sv s=1 t=5" rt21.out
grep -q "rt21 sv s=0 t=10" rt21.out
grep -q "rt21 vhdl s='1'" rt21.out

# RT8-2 + RT8-7: CRLF + tab coverage exclude file parses cleanly;
# syntax error in exclude file exits non-zero and skips output generation
cat > rt82.vhd <<'EOF'
entity rt82 is
end entity;
architecture rtl of rt82 is
begin
  process
    variable x : integer := 0;
  begin
    x := 1;
    wait;
  end process;
end architecture;
EOF
nvc --work=w_rt82 -a rt82.vhd -e --cover=statement rt82 -r
printf 'exclude\tW_RT82.RT82.*\r\n' > rt82_ok.excl
nvc --work=w_rt82 --cover-report --exclude-file=rt82_ok.excl --output=rt82_rpt_ok rt82.ncdb > rt82_ok.out 2>&1
test -d rt82_rpt_ok
! grep -qi "invalid command" rt82_ok.out

printf 'badcmd\tfoo\r\n' > rt82_bad.excl
set +e
nvc --work=w_rt82 --cover-report --exclude-file=rt82_bad.excl --output=rt82_rpt_bad rt82.ncdb > rt87_rpt.out 2>&1
rc1=$?
nvc --work=w_rt82 --cover-export --format=xml --exclude-file=rt82_bad.excl --output=rt82_bad.xml rt82.ncdb > rt87_exp.out 2>&1
rc2=$?
set -e
test "$rc1" -ne 0
test ! -d rt82_rpt_bad
test "$rc2" -ne 0
test ! -f rt82_bad.xml

# RT8-9: empty --seed="" and --cover=threshold- fail cleanly
set +e
nvc --work=w_rt85 --seed= -r rt85 > rt89_seed.out 2>&1
rc_s=$?
nvc --work=w_rt82 -e --cover=threshold- rt82 > rt89_thr.out 2>&1
rc_t=$?
set -e
test "$rc_s" -ne 0
grep -qi "invalid integer" rt89_seed.out
test "$rc_t" -ne 0
grep -qi "invalid integer" rt89_thr.out
