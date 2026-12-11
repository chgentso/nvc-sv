set -xe

unset NVC_SV_ENGINE NVC_ISLAND_FAST NVC_RTL_ISLANDS NVC_ACCESS NVC_ELAB_MIR

cmp_fst() {
    fstdump "$1" > _cmp_a.dump
    fstdump "$2" > _cmp_b.dump
    diff -u _cmp_a.dump _cmp_b.dump
    rm -f _cmp_a.dump _cmp_b.dump
}

cmp_vcd() {
    sed '/^\$date/,/^\$end/d' "$1" > _cmp_a.vcd
    sed '/^\$date/,/^\$end/d' "$2" > _cmp_b.vcd
    diff -u _cmp_a.vcd _cmp_b.vcd
    rm -f _cmp_a.vcd _cmp_b.vcd
}

# 1. SystemVerilog (--sv-engine=fast with hidden internal nets/vars/memory)
nvc --work=wsv -a $TESTDIR/regress/wave_elab_mir1.sv \
    -e --sv-engine=fast wave_elab_mir1

# Waves off still keeps internal nets hidden
NVC_SVSIM_RTSTATS=1 nvc --work=wsv -r --stats wave_elab_mir1 > sv_off.log 2>&1
grep -q 'elab_mir:yes' sv_off.log
grep -q 'SVSIM-RT: .* hidden=[1-9]' sv_off.log

# FST: saved elab_mir vs fresh lowering (NVC_ELAB_MIR=0)
nvc --work=wsv -r --stats --wave=cached.fst wave_elab_mir1 > sv_c.log 2>&1
grep -q 'elab_mir:yes' sv_c.log
NVC_ELAB_MIR=0 nvc --work=wsv -r --stats --wave=fresh.fst wave_elab_mir1 > sv_f.log 2>&1
grep -q 'elab_mir:no' sv_f.log
cmp_fst cached.fst fresh.fst

# VCD: saved elab_mir vs fresh lowering
nvc --work=wsv -r --stats --format=vcd --wave=cached.vcd wave_elab_mir1 > sv_cvcd.log 2>&1
grep -q 'elab_mir:yes' sv_cvcd.log
NVC_ELAB_MIR=0 nvc --work=wsv -r --stats --format=vcd --wave=fresh.vcd wave_elab_mir1 > sv_fvcd.log 2>&1
grep -q 'elab_mir:no' sv_fvcd.log
cmp_vcd fresh.vcd cached.vcd
grep -q 'hid_sum' cached.vcd
grep -q 'hid_w' cached.vcd
grep -q 'hid_2s' cached.vcd

# --dump-arrays: saved elab_mir vs fresh lowering
nvc --work=wsv -r --stats --dump-arrays --wave=cached_arr.fst wave_elab_mir1 > sv_carr.log 2>&1
grep -q 'elab_mir:yes' sv_carr.log
NVC_ELAB_MIR=0 nvc --work=wsv -r --stats --dump-arrays --wave=fresh_arr.fst wave_elab_mir1 > sv_farr.log 2>&1
grep -q 'elab_mir:no' sv_farr.log
cmp_fst cached_arr.fst fresh_arr.fst

# --include / --exclude: saved elab_mir vs fresh lowering
nvc --work=wsv -r --stats --include=':wave_elab_mir1:dut:hid_sum' --exclude=':wave_elab_mir1:dut:hid_w' --wave=cached_inc.fst wave_elab_mir1 > sv_cinc.log 2>&1
grep -q 'elab_mir:yes' sv_cinc.log
NVC_ELAB_MIR=0 nvc --work=wsv -r --stats --include=':wave_elab_mir1:dut:hid_sum' --exclude=':wave_elab_mir1:dut:hid_w' --wave=fresh_inc.fst wave_elab_mir1 > sv_finc.log 2>&1
grep -q 'elab_mir:no' sv_finc.log
cmp_fst cached_inc.fst fresh_inc.fst

# Single-command -e -r --wave
nvc --work=wsv1 -a $TESTDIR/regress/wave_elab_mir1.sv \
    -e --sv-engine=fast wave_elab_mir1 -r --wave=one.fst > sv_one.log 2>&1
cmp_fst one.fst fresh.fst

# 2. Mixed VHDL top over SV child: saved elab_mir with --wave
cat > vhdl_sv_top.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;

entity vhdl_sv_top is
end entity;

architecture beh of vhdl_sv_top is
  component wave_elab_mir_dut is
    port (
      clk : in  std_logic;
      rst : in  std_logic;
      a   : in  std_logic_vector(7 downto 0);
      y   : out std_logic_vector(7 downto 0)
    );
  end component;

  signal clk : std_logic := '0';
  signal rst : std_logic := '1';
  signal a   : std_logic_vector(7 downto 0) := x"11";
  signal y   : std_logic_vector(7 downto 0);
begin
  dut: component wave_elab_mir_dut
    port map (clk => clk, rst => rst, a => a, y => y);

  process
  begin
    for i in 1 to 10 loop
      clk <= '0';
      wait for 5 ns;
      if i = 2 then
        rst <= '0';
      end if;
      a <= std_logic_vector(unsigned(a) + 7);
      clk <= '1';
      wait for 5 ns;
    end loop;
    wait;
  end process;
end architecture;
EOF
nvc --work=wmix -a $TESTDIR/regress/wave_elab_mir1.sv vhdl_sv_top.vhd \
    -e --sv-engine=fast vhdl_sv_top

# Mixed FST: saved elab_mir vs fresh lowering
nvc --work=wmix -r --stats --wave=mix_c.fst vhdl_sv_top > mix_c.log 2>&1
grep -q 'elab_mir:yes' mix_c.log
NVC_ELAB_MIR=0 nvc --work=wmix -r --stats --wave=mix_f.fst vhdl_sv_top > mix_f.log 2>&1
grep -q 'elab_mir:no' mix_f.log
cmp_fst mix_c.fst mix_f.fst

# Mixed VCD: saved elab_mir vs fresh lowering
nvc --work=wmix -r --stats --format=vcd --wave=mix_c.vcd vhdl_sv_top > mix_cvcd.log 2>&1
grep -q 'elab_mir:yes' mix_cvcd.log
NVC_ELAB_MIR=0 nvc --work=wmix -r --stats --format=vcd --wave=mix_f.vcd vhdl_sv_top > mix_fvcd.log 2>&1
grep -q 'elab_mir:no' mix_fvcd.log
cmp_vcd mix_f.vcd mix_c.vcd
grep -q 'hid_sum' mix_c.vcd
grep -q 'hid_w' mix_c.vcd
grep -q 'hid_2s' mix_c.vcd
