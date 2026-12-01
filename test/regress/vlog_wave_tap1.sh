set -xe
# Checks the RTL-islands engine itself: pin it when NVC_SV_ENGINE forces svsim.
export NVC_SV_ENGINE=islands

# The copies of a clock that are only copied by the island of the copy
# leading their group are observed only by the waveform dump: the leader
# hands each change straight to the dump instead of publishing the net.
# The dump (FST and VCD) must be what NVC_RTL_ISLANDS=off writes, also when
# a force of a copy or of the root clock makes the copies run again, when a
# value is Z or X, and when the dump has no tap (NVC_ISLAND_CLK_COPY=0).

cat >wavetap1.sv <<'EOF'
module wavetap1_gate (input clk_in, input en, output clk_out);
  assign clk_out = clk_in;
endmodule

module wavetap1_cnt #(parameter INC = 1) (input clk, output logic [7:0] q);
  always @(posedge clk) q <= q + INC;
endmodule

module wavetap1;
  logic clk = 0, en = 1;
  wire c1, c2, c3;
  wire [7:0] q1, q2a, q2b, q3;

  wavetap1_gate g1 (.clk_in(clk), .en, .clk_out(c1));
  wavetap1_gate g2 (.clk_in(clk), .en, .clk_out(c2));
  wavetap1_gate g3 (.clk_in(c1), .en, .clk_out(c3));

  wavetap1_cnt #(1) u1 (.clk(c1), .q(q1));
  wavetap1_cnt #(2) u2a (.clk(c2), .q(q2a));
  wavetap1_cnt #(3) u2b (.clk(c2), .q(q2b));
  wavetap1_cnt #(5) u3 (.clk(c3), .q(q3));

  task clocks(input int n);
    repeat (n) begin
      #5 clk = 1;
      #5 clk = 0;
    end
  endtask

  initial begin
    clocks(4);
    #1 clk = 1; clk = 0;          // Zero-width pulse
    #1 clk = 1'bz;
    #1 clk = 0;
    #1 clk = 1'bx;
    #1 clk = 1;
    #1 clk = 0;
    clocks(2);
    force c2 = 1'b1;              // A copy: the group is dissolved
    clocks(3);
    release c2;
    clocks(2);
    force clk = 1'b1;
    #1 clk = 1'b0;
    clocks(2);
    release clk;
    clocks(3);
    #1 $finish;
  end
endmodule
EOF

norm() {
   fstdump "$1" | sed '/^\$date/,/^\$end/d'
}

run_mode() {
   mkdir -p $1
   ( cd $1
     export NVC_RTL_ISLANDS=$2 NVC_ISLAND_CLK_COPY=$3
     nvc -a ../wavetap1.sv -e wavetap1
     NVC_DUMP_ISLANDS=1 nvc -r --wave=w.fst wavetap1 >run.txt 2>run.err
     nvc -r --wave=w.vcd --format=vcd wavetap1 >/dev/null 2>&1
     norm w.fst >w.dump
     sed '/^\$date/,/^\$end/d' w.vcd >w.vcdn )
}

run_mode fast hier 1
run_mode nocopy hier 0
run_mode off off 1

grep -q '^ISLAND_CLK_COPY: .* taps=[1-9]' fast/run.err
! grep -q '^ISLAND_CLK_COPY: .* taps=[1-9]' nocopy/run.err

for m in fast nocopy; do
   diff -u off/w.dump $m/w.dump
   diff -u off/w.vcdn $m/w.vcdn
done
