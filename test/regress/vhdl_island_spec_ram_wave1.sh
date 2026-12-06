set -xe

# Non-8-bit (16-bit 2D and 32-bit sparse) VHDL memories observed via --wave
# (FST) must stay in speculative Mode A with per-row clean tracking and
# produce an exact FST match against --rtl-islands=off.

unset NVC_ISLAND_SPEC NVC_ISLAND_SPEC_FORCE NVC_ISLAND_SPEC_STATS
unset NVC_ISLAND_SPEC_STRESS NVC_ISLAND_SPEC_RT
export NVC_ISLAND_SPEC_START=0
export NVC_ISLAND_SPEC_HOLD_WAIT=0

flt() { grep -v -e '^\*\* Debug' -e 'not dumped by default'; }

nvc --std=2008 --work=w_off -a $TESTDIR/regress/vhdl_island_spec_ram_wave1.vhd
nvc --std=2008 --work=w_off --rtl-islands=off -e vhdl_island_spec_ram_wave1 \
    -r --wave=off.fst 2>&1 | flt > off.log
fstdump off.fst > off.dump

# Confirm both memories are actually dumped in the FST by default
grep -q 'u_r16\.mem' off.dump
grep -q 'u_r32\.mem' off.dump

export NVC_ISLAND_SPEC=1
nvc --std=2008 --work=w_s -a $TESTDIR/regress/vhdl_island_spec_ram_wave1.vhd
nvc --std=2008 --work=w_s --rtl-islands=hier -e vhdl_island_spec_ram_wave1

for st in 0 1 2 5; do
    NVC_ISLAND_SPEC_STRESS=$st NVC_ISLAND_ACT_CHECK=1 NVC_ISLAND_SPEC_STATS=2 \
        nvc --std=2008 --work=w_s -r --wave=s$st.fst \
        vhdl_island_spec_ram_wave1 2>&1 | flt > s${st}_raw.log
    grep -v '^ISLAND_SPEC' s${st}_raw.log > s$st.log
    diff -u off.log s$st.log
    fstdump s$st.fst > s$st.dump
    diff -u off.dump s$st.dump
done

# Both observed memories must stay in Mode A with zero cost pins
grep -q '^ISLAND_SPEC_RT: ticks=[0-9]* variants=2 promoted=2 in_a=2 ' s0_raw.log
grep -q '^ISLAND_SPEC_RT: cost pinned_by_cost=0 ' s0_raw.log
grep -q '^ISLAND_SPEC_RT: island=1 mode=A .* held_rows=[1-9][0-9]* ' s0_raw.log
