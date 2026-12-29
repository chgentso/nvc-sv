# Copyright (C) 2026  Christos Gentsos
set -xe

# Behavioral JIT tier-up (default O2 at 1024 calls):
# 1. Cold run triggers behavioral tier-up to O2 and compiles [behav O2].
# 2. Warm run loads cached [cache hit] ... [behav O2] directly.
# 3. NVC_JIT_BEHAV_OPT=1 compiles/loads [behav O1] without colliding with O2.
# 4. --fast-compile suppresses behavioral tier-up on both cold and warm cache.
# 5. NVC_JIT_BEHAV_OPT=0 disables behavioral tier-up cleanly.

unset NVC_FAST_COMPILE NVC_JIT_BEHAV_OPT NVC_JIT_BEHAV_REOPT NVC_JIT_HOST_CPU

CDIR="$(pwd)/jcache_behav"
CDIR_FC="$(pwd)/jcache_behav_fc"
CDIR_OFF="$(pwd)/jcache_behav_off"
rm -rf "$CDIR" "$CDIR_FC" "$CDIR_OFF"

cat >behav1.vhd <<'EOF2'
library ieee;
use ieee.std_logic_1164.all;
use ieee.numeric_std.all;
library std;
use std.textio.all;

entity behav1 is
end entity;

architecture test of behav1 is
    function hot_hash(a, b : integer; s : string) return integer is
        variable acc : integer := a;
        variable k   : integer := b;
    begin
        for i in s'range loop
            acc := ((acc * 33) + character'pos(s(i)) + k) mod 65521;
            if (acc mod 2) = 0 then
                k := (k + i * 7) mod 1021;
            else
                k := (k + i * 11 + 3) mod 1021;
            end if;
        end loop;
        return (acc + k) mod 65521;
    end function;
begin
    process
        variable sum : integer := 0;
        variable l   : line;
        constant msg : string(1 to 8) := "TierUpO2";
    begin
        for i in 1 to 1500 loop
            sum := (sum + hot_hash(i, sum mod 251, msg)) mod 65521;
        end loop;
        write(l, string'("sum="));
        write(l, sum);
        writeline(output, l);
        wait;
    end process;
end architecture;
EOF2

nvc-sv --std=2008 -a behav1.vhd -e behav1

export NVC_JIT_THRESHOLD=10
export NVC_JIT_ASYNC=0
export NVC_JIT_LOG=1
export NVC_JIT_CACHE_DIR="$CDIR"

# 1. Cold run (defaults): triggers behavioral tier-up to O2 and compiles behav O2
nvc-sv -r behav1 > cold_o2.out 2> cold_o2.log
grep -q "sum=" cold_o2.out
grep -q "HOT_HASH.*is hot: behavioral tier-up to O2" cold_o2.log
grep -q "HOT_HASH.*behav O2\].*\[cache miss\]" cold_o2.log

# 2. Warm run (defaults): loads cached [behav O2] directly with no cache miss
nvc-sv -r behav1 > warm_o2.out 2> warm_o2.log
diff -u cold_o2.out warm_o2.out
grep -q "HOT_HASH.*\[cache hit\].*\[behav O2\]" warm_o2.log
if grep -q "behavioral tier-up" warm_o2.log; then
  echo "unexpected behavioral tier-up on warm O2 run"
  exit 1
fi
if grep -q "\[cache miss\]" warm_o2.log; then
  echo "unexpected cache miss on warm O2 run"
  exit 1
fi

# 3. NVC_JIT_BEHAV_OPT=1 compiles and caches [behav O1] without colliding with O2
NVC_JIT_BEHAV_OPT=1 nvc-sv -r behav1 > cold_o1.out 2> cold_o1.log
diff -u cold_o2.out cold_o1.out
grep -q "HOT_HASH.*is hot: behavioral tier-up to O1" cold_o1.log
grep -q "HOT_HASH.*behav O1\].*\[cache miss\]" cold_o1.log

NVC_JIT_BEHAV_OPT=1 nvc-sv -r behav1 > warm_o1.out 2> warm_o1.log
diff -u cold_o2.out warm_o1.out
grep -q "HOT_HASH.*\[cache hit\].*\[behav O1\]" warm_o1.log
if grep -q "\[cache miss\]" warm_o1.log; then
  echo "unexpected cache miss on warm O1 run"
  exit 1
fi

# Confirm O2 cache entry is still intact and loads cleanly
nvc-sv -r behav1 > warm_o2_again.out 2> warm_o2_again.log
diff -u cold_o2.out warm_o2_again.out
grep -q "HOT_HASH.*\[cache hit\].*\[behav O2\]" warm_o2_again.log

# 4. --fast-compile suppresses behavioral tier-up on cold and warm cache
NVC_JIT_CACHE_DIR="$CDIR_FC" nvc-sv --fast-compile -r behav1 > fc_cold.out 2> fc_cold.log
diff -u cold_o2.out fc_cold.out
if grep -qE "behavioral tier-up|behav O[12]" fc_cold.log; then
  echo "unexpected behavioral tier-up under --fast-compile (cold)"
  exit 1
fi

nvc-sv --fast-compile -r behav1 > fc_warm.out 2> fc_warm.log
diff -u cold_o2.out fc_warm.out
if grep -qE "behavioral tier-up|behav O[12]" fc_warm.log; then
  echo "unexpected behavioral tier-up under --fast-compile (warm)"
  exit 1
fi

# 5. NVC_JIT_BEHAV_OPT=0 disables behavioral tier-up cleanly (cold and warm)
NVC_JIT_CACHE_DIR="$CDIR_OFF" NVC_JIT_BEHAV_OPT=0 nvc-sv -r behav1 > off_cold.out 2> off_cold.log
diff -u cold_o2.out off_cold.out
if grep -qE "behavioral tier-up|behav O[12]" off_cold.log; then
  echo "unexpected behavioral tier-up under NVC_JIT_BEHAV_OPT=0 (cold)"
  exit 1
fi

NVC_JIT_BEHAV_OPT=0 nvc-sv -r behav1 > off_warm.out 2> off_warm.log
diff -u cold_o2.out off_warm.out
if grep -qE "behavioral tier-up|behav O[12]" off_warm.log; then
  echo "unexpected behavioral tier-up under NVC_JIT_BEHAV_OPT=0 (warm)"
  exit 1
fi

rm -rf "$CDIR" "$CDIR_FC" "$CDIR_OFF"
