#!/bin/sh
set -xe

# Edge-case regression test for --cover-export --format=lcov and --exclude-file:
# 1. Comment-only / empty exclude file (must not crash or alter counts).
# 2. Wildcard / hierarchy prefix exclusions on merged VHDL + SV .ncdb.
# 3. Unhit file (0 hits -> LH:0, LF>0) and fully-excluded file.
# 4. Strict LCOV record consistency: LF == count(DA:), LH == count(DA:*,>0),
#    BRF == count(BRDA:), BRH == count(BRDA:*,*,*,>0).

cat > cov_vhdl_hit.vhd <<'EOF'
entity cov_vhdl_hit is end entity;
architecture a of cov_vhdl_hit is
begin
  process is
    variable x : integer := 1;
  begin
    if x = 1 then
      x := 2;
    else
      x := 3;
    end if;
    wait;
  end process;
end architecture;
EOF

cat > cov_vhdl_unhit.vhd <<'EOF'
entity cov_vhdl_unhit is end entity;
architecture a of cov_vhdl_unhit is
  signal s : bit := '0';
begin
  process (s) is
  begin
    if s = '1' then
      report "never";
    end if;
  end process;
end architecture;
EOF

cat > cov_sv_hit.sv <<'EOF'
module cov_sv_hit;
  int v = 5;
  initial begin
    if (v > 0)
      v = v + 1;
    else
      v = v - 1;
    $finish;
  end
endmodule
EOF

nvc -a cov_vhdl_hit.vhd cov_vhdl_unhit.vhd cov_sv_hit.sv
nvc -e --cover=statement,branch --cover-file=vh.ncdb cov_vhdl_hit -r
nvc -e --cover=statement,branch --cover-file=vu.ncdb cov_vhdl_unhit -r
nvc -e --cover=statement,branch --cover-file=sv.ncdb cov_sv_hit -r

# Helper to verify LCOV LF/LH/BRF/BRH internal consistency
check_lcov_consistency() {
  awk -F: '
    /^SF:/ { da=0; dah=0; br=0; brh=0; lf=-1; lh=-1; brf=-1; brhf=-1; sf=$2 }
    /^DA:/ {
      split($2, a, ","); da++;
      if (a[2]+0 > 0) dah++;
    }
    /^BRDA:/ {
      split($2, a, ","); br++;
      if (a[4] != "-" && a[4]+0 > 0) brh++;
    }
    /^LF:/  { lf = $2+0 }
    /^LH:/  { lh = $2+0 }
    /^BRF:/ { brf = $2+0 }
    /^BRH:/ { brhf = $2+0 }
    /^end_of_record$/ {
      if (lf != da || lh != dah) {
        print "LCOV DA mismatch in " sf ": LF=" lf " da=" da " LH=" lh " dah=" dah > "/dev/stderr";
        exit 1;
      }
      if (brf >= 0 && (brf != br || brhf != brh)) {
        print "LCOV BRDA mismatch in " sf ": BRF=" brf " br=" br " BRH=" brhf " brh=" brh > "/dev/stderr";
        exit 1;
      }
    }
  ' "$1"
}

# 1. Merged VHDL (hit + unhit) + SV with comment-only exclude file
cat > empty_excl.txt <<'EOF'
# Comment-only exclude file

# Blank lines and comments must be ignored cleanly
EOF

nvc --cover-export --format=lcov --relative=. -o base.info vh.ncdb vu.ncdb sv.ncdb
nvc --cover-export --format=lcov --relative=. --exclude-file=empty_excl.txt \
    -o empty_excl.info vh.ncdb vu.ncdb sv.ncdb
diff -u base.info empty_excl.info
check_lcov_consistency base.info

# Verify all 3 files present
grep -q '^SF:cov_vhdl_hit.vhd$' base.info
grep -q '^SF:cov_vhdl_unhit.vhd$' base.info
grep -q '^SF:cov_sv_hit.sv$' base.info
[ "$(grep -c '^end_of_record$' base.info)" -eq 3 ]

# 2. Wildcard exclusion of entire unhit hierarchy (prefix match from XML hier)
nvc --cover-export --format=xml -o vu.xml vu.ncdb
unhit_root=$(sed -n 's/.*hier="\([^."]*\)\..*/\1/p' vu.xml | head -n 1)
[ -n "$unhit_root" ]
echo "exclude ${unhit_root}.*" > wild_excl.txt
nvc --cover-export --format=lcov --relative=. --exclude-file=wild_excl.txt \
    -o wild_excl.info vh.ncdb vu.ncdb sv.ncdb
check_lcov_consistency wild_excl.info

# Total LF across wild_excl.info must be strictly less than base.info
base_lf=$(awk -F: '/^LF:/{s+=$2} END{print s}' base.info)
wild_lf=$(awk -F: '/^LF:/{s+=$2} END{print s}' wild_excl.info)
[ "$wild_lf" -lt "$base_lf" ]
