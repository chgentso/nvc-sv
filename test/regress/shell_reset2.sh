set -xe

# Two shell commands in one invocation (-i, then --do) each need their own
# model: a model cannot be reset twice (debug builds assert on the thread
# TLAB left from the first reset).

cat >shreset2.vhd <<'VHD'
entity shreset2 is end;
architecture a of shreset2 is
  signal s : integer := 1;
begin
  process begin
    wait for 1 ns;
    s <= 2;
    wait;
  end process;
end;
VHD

cat >shreset2.tcl <<'TCL'
run 2 ns
puts "s=[examine /s]"
exit
TCL

nvc -a shreset2.vhd -e shreset2 -i --do shreset2.tcl </dev/null >out.txt 2>&1
cat out.txt
grep -qF 's=2' out.txt
