#!/bin/sh
set -xe

# Regression test for mixed-language SV -> VHDL -> SV boundary X/Z
# preservation across --rtl-islands=off, --sv-engine=fast, and
# --sv-engine=core + --vhdl-engine=core (headless and --wave).

unset NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SV_ENGINE NVC_VHDL_ENGINE NVC_SIM_THREADS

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

(cd d_mx_core
 nvc -r --wave=../mx.fst --format=fst mixed_sv_top > ../mx_wave.txt
)

diff -u mx_off.txt mx_fast.txt
diff -u mx_off.txt mx_core.txt
diff -u mx_off.txt mx_wave.txt
test -s mx.fst
grep -q 'M0 din=01xz10zx vd=01xz10zx' mx_off.txt
grep -q 'M2 din=xxxxzzzz vd=xxxxzzzz vq=xxxxzzzz sd=xxxxzzzz' mx_off.txt
grep -q 'M3 din=10100101 vd=10100101 vq=10100101 sd=10100101' mx_off.txt
