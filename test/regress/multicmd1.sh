set -xe

pwd
which nvc

cat >a.vhd <<EOF
entity multicmd1_a is
end entity;

architecture test of multicmd1_a is
begin
    process is
    begin
        report "first";
        wait;
    end process;
end architecture;
EOF

cat >b.vhd <<EOF
entity multicmd1_b is
end entity;

architecture test of multicmd1_b is
begin
    process is
    begin
        report "second";
        wait;
    end process;
end architecture;
EOF

# Analysis after an elaboration in the same process must release the
# model of the first design before the JIT is destroyed
nvc -a a.vhd -e multicmd1_a -a b.vhd -e multicmd1_b -r >out.txt 2>&1 || { cat out.txt; exit 1; }
grep -q second out.txt
if grep -q first out.txt; then exit 1; fi
