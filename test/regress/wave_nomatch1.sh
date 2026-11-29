set -xe

# An --include glob that matches no signal (and --exclude of everything)
# leaves an empty dump: a valid empty VCD and FST file with a warning, not
# a fatal error in the conversion of the temporary FST file

cat >t.sv <<'EOS'
module t;
  logic clk = 0;
  logic [3:0] cnt = 0;
  always #5 clk = ~clk;
  always @(posedge clk) cnt <= cnt + 1;
  initial #40 $finish;
endmodule
EOS

cat >t.vhd <<'EOS'
entity t is end entity;
architecture a of t is
  signal clk : bit;
begin
  clk <= not clk after 5 ns;
  process is begin wait for 40 ns; std.env.finish; end process;
end architecture;
EOS

for src in t.sv t.vhd; do
  nvc --std=2008 -a $src -e t
  for opts in "--include=nomatch*" "--exclude=*"; do
    for fmt in vcd fst; do
      rm -f out.$fmt
      nvc -r t --format=$fmt --wave=out.$fmt "$opts" 2>err.log
      test -s out.$fmt
      grep -q 'no signals are selected for the waveform dump' err.log
    done
  done
  nvc -r t --format=vcd --wave=out.vcd --include=nomatch* 2>/dev/null
  grep -q '^\$enddefinitions \$end' out.vcd
  if grep -q '^\$var' out.vcd; then exit 1; fi
  # A glob that matches still dumps
  nvc -r t --format=vcd --wave=out2.vcd --include=':t:clk' 2>/dev/null
  grep -q '^\$var' out2.vcd
done
