set -xe

# Verify mixed SV->VHDL elaboration MIR persistence when a VHDL island rejects
# a combinational process during lowering and rebuilds (vi_lower_ctx), and when
# speculative Mode A variants are lowered eagerly for persistence and reset
# cleanly across elaboration/reheat contexts (vhdl_island_lower_forget).

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_SVSIM_STATS NVC_ELAB_MIR
unset NVC_ISLAND_SPEC NVC_ISLAND_SPEC_FORCE NVC_ISLAND_SPEC_STATS
unset NVC_ISLAND_SPEC_STRESS NVC_ISLAND_SPEC_RT NVC_LOWER_VERBOSE NVC_ACCESS
unset NVC_LOWER_THREADS NVC_DUMP_ISLANDS

strip_debug() {
  awk '
    /^\*\* Debug:/ { skip=1; next }
    skip && /^   / { next }
    { skip=0 }
    /^\*\* Note: setup:/ { next }
    /^\*\* Note:.*\$finish called/ { skip_note=1; next }
    skip_note && /^   (Initial|Always) procedure / { skip_note=0; next }
    { skip_note=0 }
    /^(SVSIM|VHDL_ISLAND_|ISLAND_|writing .* waveform|JIT code footprint:|\[cache )/ { next }
    { print }
  '
}

cat >dut.vhd <<'VHDL_EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

package isl_pkg is
   type t_slot_stat is record
      full  : std_logic;
      empty : std_logic;
   end record;

   type t_slot_cfg is record
      limit_bits : natural;
   end record;

   constant c_SLOT_CFG : t_slot_cfg := (limit_bits => 2);
end package;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.isl_pkg.all;

entity isl_slot_nv is
   port (
      clk_i : in  std_logic;
      a_i   : in  std_logic_vector(40 downto 0);
      b_i   : in  std_logic_vector(40 downto 0);
      nv_o  : out std_logic
   );
end entity;

architecture rtl of isl_slot_nv is
   signal nv_r : std_logic := '0';
begin
   process(clk_i)
      variable nz : std_logic;
   begin
      if rising_edge(clk_i) then
         if to_integer(unsigned(x"0000000000" & a_i(23 downto 0))
                       xor unsigned(x"0000000000" & b_i(23 downto 0)))
               mod 3 = 0 then
            nz := '1';
         else
            nz := '0';
         end if;
         nv_r <= nz;
      end if;
   end process;
   nv_o <= nv_r;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
use work.isl_pkg.all;

entity isl_slot_dut is
   generic (
      g_CONFIG : t_slot_cfg := c_SLOT_CFG
   );
   port (
      clk_i   : in  std_logic;
      rst_n_i : in  std_logic;
      push_i  : in  std_logic;
      pop_i   : in  std_logic;
      stat_o  : out t_slot_stat;
      occ_o   : out std_logic_vector(7 downto 0)
   );
end entity;

architecture rtl of isl_slot_dut is
   signal occupied : unsigned(7 downto 0) := (others => '0');
   signal full_s   : std_logic;
   signal empty_s  : std_logic;
   signal q_write  : std_logic;
   signal q_read   : std_logic;
begin
   q_write <= '1' when push_i = '1' and full_s = '0' else '0';
   q_read  <= '1' when pop_i = '1'  and empty_s = '0' else '0';

   p_counters : process(clk_i)
   begin
      if rising_edge(clk_i) then
         if rst_n_i = '0' then
            occupied <= (others => '0');
         else
            if q_write = '1' then
               assert full_s = '0' severity failure;
            end if;
            if q_read = '1' then
               assert empty_s = '0' severity failure;
            end if;

            if q_write = '1' and q_read = '0' then
               occupied <= occupied + 1;
            elsif q_write = '0' and q_read = '1' then
               occupied <= occupied - 1;
            end if;
         end if;
      end if;
   end process;

   -- Record generic (T_RECORD_REF) causes vi_build_comb_unit() to reject
   -- this process and call vi_reject_failed() + vhdl_island_rebuild(),
   -- shrinking the island while keeping q_read/q_write/empty_s fused.
   full_s  <= '1' when occupied = 2**g_CONFIG.limit_bits else '0';
   empty_s <= '1' when occupied = 0 else '0';
   occ_o   <= std_logic_vector(occupied);
   stat_o  <= (full => full_s, empty => empty_s);
end architecture;
VHDL_EOF

cat >top.sv <<'SV_EOF'
import isl_pkg::*;

module svsim_elab_mir_vhdl_isl1;
   logic        clk = 1'b0;
   logic        rst_n = 1'b0;
   logic        push = 1'b0;
   logic        pop = 1'b0;
   logic [40:0] a = 41'd0;
   logic [40:0] b = 41'd0;
   t_slot_stat  stat;
   logic [7:0]  occ;
   logic        nv;

   always #5 clk = ~clk;

   isl_slot_dut u_dut (
      .clk_i   (clk),
      .rst_n_i (rst_n),
      .push_i  (push),
      .pop_i   (pop),
      .stat_o  (stat),
      .occ_o   (occ)
   );

   isl_slot_nv u_nv (
      .clk_i (clk),
      .a_i   (a),
      .b_i   (b),
      .nv_o  (nv)
   );

   initial begin
      repeat (3) @(posedge clk);
      #1;
      if (stat.empty !== 1'b1 || stat.full !== 1'b0 || occ !== 8'd0)
         $fatal(1, "reset stat mismatch: full=%b empty=%b occ=%0d",
                stat.full, stat.empty, occ);

      rst_n = 1'b1;
      for (int i = 0; i < 12; i++) begin
         a = 41'(i * 977);
         b = 41'(i * 31337);
         push = (i < 5) || (i == 9);
         pop  = (i >= 5 && i < 10);
         @(posedge clk);
         #1;
         $display("STEP %0d occ=%0d full=%b empty=%b nv=%b",
                  i, occ, stat.full, stat.empty, nv);
      end
      $display("PASSED");
      $finish;
   end
endmodule
SV_EOF

export NVC_ISLAND_SPEC_START=0
export NVC_JIT_THRESHOLD=1 NVC_JIT_ASYNC=0
export NVC_JIT_CACHE_DIR="$(pwd)/jcache"
rm -rf "$NVC_JIT_CACHE_DIR"

# 0. Reference run with --rtl-islands=off + verify reject/rebuild & Mode A info
nvc --std=2008 --work=w_off -a dut.vhd top.sv
nvc --std=2008 --work=w_off --rtl-islands=off -e svsim_elab_mir_vhdl_isl1
nvc --std=2008 --work=w_off -r svsim_elab_mir_vhdl_isl1 > ref.raw 2>&1
strip_debug < ref.raw > ref.txt
grep -q '^PASSED$' ref.txt

NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_dump -a dut.vhd top.sv
NVC_DUMP_ISLANDS=1 nvc --std=2008 --work=w_dump -e svsim_elab_mir_vhdl_isl1 > dump_e.txt 2>&1
grep -q '^VHDL_ISLAND_REJECT:.*u_dut.*reason=lower expr T_RECORD_REF' dump_e.txt
grep -q '^VHDL_ISLAND_INFO:.*u_dut.*a_variant=yes' dump_e.txt
grep -q '^VHDL_ISLAND_INFO:.*u_nv.*a_variant=no' dump_e.txt

# 1. Split -e then -r with .elab.mir (default NVC_ISLAND_SPEC=1) + --stats check
nvc --std=2008 --work=w_mir -a dut.vhd top.sv
nvc --std=2008 --work=w_mir -e svsim_elab_mir_vhdl_isl1
test -f w_mir/W_MIR.SVSIM_ELAB_MIR_VHDL_ISL1.elab.mir
nvc --std=2008 --work=w_mir -r --stats svsim_elab_mir_vhdl_isl1 > mir_split.raw 2>&1
grep -q 'elab_mir:yes recovered:0' mir_split.raw
strip_debug < mir_split.raw > mir_split.txt
diff -u ref.txt mir_split.txt

# 2. Split -e then -r with NVC_ELAB_MIR=0 on the same work library
NVC_ELAB_MIR=0 nvc --std=2008 --work=w_mir -r svsim_elab_mir_vhdl_isl1 > nomir_split.raw 2>&1
strip_debug < nomir_split.raw > nomir_split.txt
diff -u ref.txt nomir_split.txt

# 3. Split -e then -r with NVC_ISLAND_SPEC=0
NVC_ISLAND_SPEC=0 nvc --std=2008 --work=w_nospec -a dut.vhd top.sv
NVC_ISLAND_SPEC=0 nvc --std=2008 --work=w_nospec -e svsim_elab_mir_vhdl_isl1
test -f w_nospec/W_NOSPEC.SVSIM_ELAB_MIR_VHDL_ISL1.elab.mir
NVC_ISLAND_SPEC=0 nvc --std=2008 --work=w_nospec -r svsim_elab_mir_vhdl_isl1 > nospec_split.raw 2>&1
strip_debug < nospec_split.raw > nospec_split.txt
diff -u ref.txt nospec_split.txt

# 4. One-command -e ... -r ... (default NVC_ISLAND_SPEC=1, both ELAB_MIR=1 and 0)
nvc --std=2008 --work=w_one1 -a dut.vhd top.sv -e svsim_elab_mir_vhdl_isl1 -r > one_mir.raw 2>&1
strip_debug < one_mir.raw > one_mir.txt
diff -u ref.txt one_mir.txt

NVC_ELAB_MIR=0 nvc --std=2008 --work=w_one0 -a dut.vhd top.sv -e svsim_elab_mir_vhdl_isl1 -r > one_nomir.raw 2>&1
strip_debug < one_nomir.raw > one_nomir.txt
diff -u ref.txt one_nomir.txt

rm -rf "$NVC_JIT_CACHE_DIR"
