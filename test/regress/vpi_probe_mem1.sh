set -xe

# Values an island has to keep exact for a late observer: an uninitialised
# memory (reads give X), a memory read with an unknown and with an
# out-of-range index, a division by zero, a memory loaded by $readmemh from
# another module by its hierarchical name, and a write to an unknown address
# (dropped).  A VPI client reads, observes and scans all of them after the
# start.  Every island mode must log what --rtl-islands=off logs.

. "$TESTDIR/regress/probe_common.sh"

cat >mem.hex <<'EOF'
a
b
c
d
EOF

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module leaf (input logic clk, input logic [3:0] d, input logic [3:0] idx,
             output logic [3:0] rd, output logic [3:0] dv);
  logic [3:0] ram [0:3];
  logic [3:0] cnt = 4'd0;
  logic [3:0] den = 4'd0;
  always_ff @(posedge clk) begin
    cnt <= cnt + d;
    if (d[3:2] == 2'd0)
      ram[d[1:0]] <= cnt;
    den <= den + 4'd1;
  end
  assign rd = ram[idx];
  assign dv = (cnt + 4'd8) / den;
endmodule

module top;
  logic clk = 0;
  logic [3:0] d = 4'd1;
  logic [3:0] idx = 4'd2;
  wire [3:0] rd, dv;
  leaf u1 (.clk(clk), .d(d), .idx(idx), .rd(rd), .dv(dv));
  always #5 clk = ~clk;
  always @(negedge clk) d <= d + 4'd1;
  initial begin
    #3 idx = 4'd7;          // out of range
    #14 idx = 4'bx1x1;      // unknown
    #14 idx = 4'd1;
    #3 $readmemh("mem.hex", u1.ram);
    #10 idx = 4'd0;
    #10 idx = 4'd3;
    #60 $finish;
  end
endmodule
EOF

export NVC_PROBE_SCRIPT='1:get:top.rd;4:get:top.u1.ram[2];10:get:top.dv;20:get:top.rd;20:cb:top.rd;20:cb:top.dv;22:get:top.u1.ram[0];33:scan;36:get:top.u1.ram[1];36:cb:top.u1.ram[1];48:get:top.rd;60:scan;70:cball:;100:scan'
probe_modes vpi_probe top t.sv

grep -q 'get top.u1.ram\[2\]' ref.log
grep -q 'P digest' ref.log
