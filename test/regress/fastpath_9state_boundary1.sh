#!/bin/sh
set -xe

# Regression & stress test for 2-state / 4-state / 9-state LRM truth-table
# & mixed-language boundary conservation:
# 1. IEEE 1164 9-state algebraic identities that MUST NOT be simplified
#    unsoundly ('U' xor 'U' = 'U', 'X' xor 'X' = 'X', 'Z' xor 'Z' = 'X',
#    a and not a, a or not a, same-delta clock edge + U/X injection)
#    across --vhdl-engine=off, --vhdl-engine=core, Mode-A spec stress.
# 2. Mixed-language SV -> VHDL -> SV and VHDL -> SV -> VHDL preservation
#    of all 4-state/9-state values (0, 1, X, Z, U, W, L, H) across
#    --rtl-islands=off, default, --sv-engine=fast, --sv-engine=core.

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SV_ENGINE NVC_VHDL_ENGINE NVC_SIM_THREADS

# Part 1: IEEE 1164 9-state truth-table conservation in VHDL fast paths
cat > vhdl_9state.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity dut_9state is
  port (
    clk   : in  std_logic;
    a     : in  std_logic_vector(8 downto 0);
    b     : in  std_logic_vector(8 downto 0);
    y_xor : out std_logic_vector(8 downto 0);
    y_and : out std_logic_vector(8 downto 0);
    y_or  : out std_logic_vector(8 downto 0);
    y_reg : out std_logic_vector(8 downto 0)
  );
end entity;

architecture rtl of dut_9state is
  signal r_u : std_logic_vector(8 downto 0); -- starts all 'U'
begin
  -- Self-cancellation patterns: must preserve 'U'/'X' per IEEE 1164
  y_xor <= a xor a;
  y_and <= a and (not a);
  y_or  <= a or (not a);

  process (clk) is
  begin
    if rising_edge(clk) then
      r_u <= (a xor b) xor (r_u and "000000000");
    end if;
  end process;
  y_reg <= r_u;
end architecture;

library ieee;
use ieee.std_logic_1164.all;

entity tb_9state is end entity;

architecture sim of tb_9state is
  signal clk : std_logic := '0';
  signal a   : std_logic_vector(8 downto 0) := "UX01ZWLH-";
  signal b   : std_logic_vector(8 downto 0) := "UX01ZWLH-";
  signal y_xor, y_and, y_or, y_reg : std_logic_vector(8 downto 0);
begin
  u : entity work.dut_9state port map (clk, a, b, y_xor, y_and, y_or, y_reg);
  stim : process is
  begin
    wait for 5 ns;
    report "T0 xor=" & to_string(y_xor) & " and=" & to_string(y_and) &
           " or=" & to_string(y_or) & " reg=" & to_string(y_reg);
    -- Same-delta clock edge + input change with U/X/Z
    a <= "UX01ZWLH-";
    b <= "000000000";
    clk <= '1';
    wait for 5 ns;
    report "T1 xor=" & to_string(y_xor) & " and=" & to_string(y_and) &
           " or=" & to_string(y_or) & " reg=" & to_string(y_reg);
    clk <= '0';
    wait for 5 ns;
    a <= "010101010";
    b <= "101010101";
    clk <= '1';
    wait for 5 ns;
    report "T2 xor=" & to_string(y_xor) & " and=" & to_string(y_and) &
           " or=" & to_string(y_or) & " reg=" & to_string(y_reg);
    wait;
  end process;
end architecture;
EOF

mkdir -p d_voff d_vcore d_vspec
(cd d_voff
 nvc --std=2008 -a ../vhdl_9state.vhd
 nvc --std=2008 --vhdl-engine=off --rtl-islands=off -e tb_9state
 nvc --std=2008 -r tb_9state 2>&1 | grep -v '^\*\* Debug:' > ../v_off.log
)
(cd d_vcore
 nvc --std=2008 -a ../vhdl_9state.vhd
 nvc --std=2008 --vhdl-engine=core -e tb_9state
 nvc --std=2008 -r tb_9state 2>&1 | grep -v '^\*\* Debug:' > ../v_core.log
 nvc --std=2008 -r --wave=../v9.fst --format=fst tb_9state 2>&1 | grep -v '^\*\* Debug:' > ../v_wave.log
)
(cd d_vspec
 nvc --std=2008 -a ../vhdl_9state.vhd
 nvc --std=2008 -e tb_9state
 NVC_ISLAND_SPEC_FORCE=A NVC_ISLAND_SPEC_STRESS=2 NVC_ISLAND_SPEC_START=0 \
   nvc --std=2008 -r tb_9state 2>&1 | grep -v '^\*\* Debug:' > ../v_spec.log
)

diff -u v_off.log v_core.log
diff -u v_off.log v_wave.log
diff -u v_off.log v_spec.log
# IEEE 1164: 'U' xor 'U' = 'U', 'X' xor 'X' = 'X', 'Z' xor 'Z' = 'X', '0'/'1'/'L'/'H' self-xor = '0'
grep -q 'T0 xor=UX00XX00X' v_off.log

# Part 2: Mixed-language SV -> VHDL -> SV boundary X/Z preservation
cat > mid_vhdl.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity mid_vhdl is
  port (
    clk  : in  std_logic;
    din  : in  std_logic_vector(7 downto 0);
    dout : out std_logic_vector(7 downto 0);
    qout : out std_logic_vector(7 downto 0)
  );
end entity;

architecture rtl of mid_vhdl is
  signal r : std_logic_vector(7 downto 0) := (others => '0');
begin
  dout <= din;
  process (clk) is
  begin
    if rising_edge(clk) then
      r <= din;
    end if;
  end process;
  qout <= r;
end architecture;
EOF

cat > top_sv.sv <<'EOF'
module sv_leaf (
  input  logic       clk,
  input  logic [7:0] din,
  output logic [7:0] dout
);
  logic [7:0] r;
  always @(posedge clk)
    r <= din;
  assign dout = r;
endmodule

module mixed_sv_top;
  logic       clk = 1'b0;
  logic [7:0] din = 8'b01xz_10zx;
  wire  [7:0] v_dout, v_qout, s_dout;

  mid_vhdl u_vhdl (.clk(clk), .din(din), .dout(v_dout), .qout(v_qout));
  sv_leaf  u_sv   (.clk(clk), .din(v_dout), .dout(s_dout));

  initial begin
    #5;
    $display("M0 din=%b vd=%b vq=%b sd=%b", din, v_dout, v_qout, s_dout);
    // Same-delta clock edge + X/Z transition
    clk = 1'b1;
    #5;
    $display("M1 din=%b vd=%b vq=%b sd=%b", din, v_dout, v_qout, s_dout);
    clk = 1'b0;
    din = 8'bxxxx_zzzz;
    #5;
    clk = 1'b1;
    #5;
    $display("M2 din=%b vd=%b vq=%b sd=%b", din, v_dout, v_qout, s_dout);
    clk = 1'b0;
    din = 8'b1010_0101;
    #5;
    clk = 1'b1;
    #5;
    $display("M3 din=%b vd=%b vq=%b sd=%b", din, v_dout, v_qout, s_dout);
    $finish;
  end
endmodule
EOF

for cfg in off fast core; do
  mkdir -p d_mx_$cfg
  (cd d_mx_$cfg
   nvc --std=2008 -a ../mid_vhdl.vhd
   nvc -a ../top_sv.sv
   if [ "$cfg" = "off" ]; then
     nvc -e --rtl-islands=off --vhdl-engine=off mixed_sv_top
   else
     nvc -e --sv-engine=$cfg --vhdl-engine=core mixed_sv_top
   fi
   nvc -r mixed_sv_top > ../mx_${cfg}.txt
  )
done

diff -u mx_off.txt mx_fast.txt
diff -u mx_off.txt mx_core.txt
grep -q 'M0 din=01xz10zx vd=01xz10zx' mx_off.txt
grep -q 'M2 din=xxxxzzzz vd=xxxxzzzz vq=xxxxzzzz sd=xxxxzzzz' mx_off.txt
grep -q 'M3 din=10100101 vd=10100101 vq=10100101 sd=10100101' mx_off.txt
