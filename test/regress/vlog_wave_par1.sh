set -xe

# The FST writer compresses the blocks of value changes on a thread of its
# own, except while the file is read during the simulation (--wave-flush):
# the dump must be the same either way.

cat >wavepar1.sv <<'EOF'
module wavepar1;
  logic clk = 0;
  logic [7:0] cnt = 0;
  logic [39:0] wide = 0;
  logic [3:0] st = 4'bx;
  always #5 clk = ~clk;
  always @(posedge clk) begin
    cnt <= cnt + 1;
    wide <= {wide[38:0], ~wide[39]};
    st <= (cnt[2:0] == 3'b111) ? 4'bz : cnt[3:0];
  end
  initial begin
    #5000 $finish;
  end
endmodule
EOF

nvc -a wavepar1.sv -e wavepar1
nvc -r --wave=par.fst wavepar1
nvc -r --wave=ser.fst --wave-flush=1000 wavepar1

fstdump par.fst | sed '/^\$date/,/^\$end/d' >par.dump
fstdump ser.fst | sed '/^\$date/,/^\$end/d' >ser.dump

diff -u ser.dump par.dump
test $(wc -l <par.dump) -gt 1000
