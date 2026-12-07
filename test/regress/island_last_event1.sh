set -xe

# Repeated last_event / last_active queries on island-owned VHDL signals and
# svsim-owned Verilog signals feeding a specify path must stay exact after the
# first observer attachment sets SIG_F_OBSERVED.

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS

cat >le_vhdl.vhd <<'EOF2'
library ieee;
use ieee.std_logic_1164.all;

entity le_vhdl is
end entity;

architecture rtl of le_vhdl is
  signal clk : std_logic := '0';
  signal d   : std_logic := '0';
  signal q   : std_logic := '0';
begin
  -- Island-eligible FF process
  process (clk)
  begin
    if rising_edge(clk) then
      q <= d;
    end if;
  end process;

  -- Kernel observer repeatedly querying q'last_event and q'last_active
  process
  begin
    for i in 1 to 6 loop
      d <= not d;
      wait for 5 ns;
      clk <= '1';
      wait for 2 ns;
      report "step=" & integer'image(i)
             & " q=" & std_logic'image(q)
             & " le=" & time'image(q'last_event)
             & " la=" & time'image(q'last_active);
      wait for 3 ns;
      clk <= '0';
      wait for 5 ns;
      report "mid=" & integer'image(i)
             & " le=" & time'image(q'last_event)
             & " la=" & time'image(q'last_active);
    end loop;
    wait;
  end process;
end architecture;
EOF2

cat >le_sv.v <<'EOF2'
`timescale 1ns/1ps

module src_ff (output reg q = 0, input clk, input d);
  always @(posedge clk) q <= d;
endmodule

module dst_path (output y, input a, input b);
  assign y = a ^ b;
  specify
    (a => y) = (2, 3);
    (b => y) = (4, 5);
  endspecify
endmodule

module le_sv;
  reg clk = 0, d = 0, b = 0;
  wire q, y;
  src_ff   u0 (.q(q), .clk(clk), .d(d));
  dst_path u1 (.y(y), .a(q), .b(b));

  always @(y) $display("%0.3f y=%b", $realtime, y);

  initial begin
    #10 d = 1; clk = 1;
    #10 clk = 0;
    #10 b = 1;
    #10 d = 0; clk = 1;
    #10 clk = 0;
    #10 b = 0;
    #20 $finish;
  end
endmodule
EOF2

run() {
  local tag=$1; shift
  "$@" >$tag.raw 2>&1 || true
  grep -v '^\*\* Debug:' $tag.raw | grep -v '\$finish called' \
    | grep -v "^   Initial procedure" > $tag.txt
}

nvc --work=wvo -a le_vhdl.vhd -e --rtl-islands=off le_vhdl
nvc --work=wvd -a le_vhdl.vhd -e le_vhdl
run vo nvc --work=wvo -r le_vhdl
run vd nvc --work=wvd -r le_vhdl
diff -u vo.txt vd.txt

nvc --work=wso -a le_sv.v -e --rtl-islands=off le_sv
nvc --work=wsd -a le_sv.v -e le_sv
nvc --work=wsf -a le_sv.v -e --sv-engine=fast le_sv
run so nvc --work=wso -r le_sv
run sd nvc --work=wsd -r le_sv
run sf nvc --work=wsf -r le_sv
diff -u so.txt sd.txt
diff -u so.txt sf.txt
