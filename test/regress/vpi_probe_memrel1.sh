set -xe

# Island memories whose kernel copy is given back after the reset
# (NVC_ISLAND_MEM_RELEASE, here from 4 KiB; the copies are 12 KiB) read,
# forced, released and written by a late VPI client
# (test/vpi/vpi_probe.c): an x-initialised RAM (released: refilled with
# its initial value when the client attaches) beside a zero-initialised
# RAM and a RAM with non-uniform declared initial values.  Only a kernel
# copy that holds one repeated initial value in every element of its
# three thirds is released (island_memrel_matches).  Every island mode
# must log what --rtl-islands=off logs, the default one also with the
# released pages made inaccessible (NVC_ISLAND_MEM_RELEASE=2).

. "$TESTDIR/regress/probe_common.sh"

unset NVC_SV_ENGINE   # Island memories, not svsim ones (svsim_memrel2)

cat >t.sv <<'EOF'
`timescale 1ns/1ns
module ram (input logic clk, we, input logic [12:0] wa, ra,
            input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mem [0:511];
  always_ff @(posedge clk) begin
    if (we) mem[wa] <= d;
    q <= mem[ra];
  end
endmodule

module zram (input logic clk, we, input logic [12:0] wa, ra,
             input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mem [0:511] = '{default: 8'h00};
  always_ff @(posedge clk) begin
    if (we) mem[wa] <= d;
    q <= mem[ra];
  end
endmodule

module iram (input logic clk, we, input logic [12:0] wa, ra,
             input logic [7:0] d, output logic [7:0] q);
  logic [7:0] mem [0:511] = '{1: 8'h5a, 2: 8'h6b, 29: 8'h7c, 300: 8'h8d,
                               default: 8'hxx};
  always_ff @(posedge clk) begin
    if (we) mem[wa] <= d;
    q <= mem[ra];
  end
endmodule

module top;
  logic clk = 0, we = 0;
  logic [12:0] wa = 0, ra = 0;
  logic [7:0] d = 8'h11;
  wire [7:0] q0, q1, q2;
  ram  u0 (.clk, .we, .wa, .ra, .d, .q(q0));
  zram u1 (.clk, .we, .wa, .ra, .d, .q(q1));
  iram u2 (.clk, .we, .wa, .ra, .d, .q(q2));
  always #5 clk = ~clk;
  always @(negedge clk) begin
    we <= $time > 20 && $time < 90;
    wa <= wa + 13'd3;
    ra <= ra == 13'd30 ? 13'd300 : ra + 13'd1;
    d <= d * 8'd5 + 8'd3;
  end
  initial #171 $finish;
end
EOF
sed -i 's/^end$/endmodule/' t.sv

export NVC_ISLAND_MEM_RELEASE_MIN=4096
export NVC_PROBE_SCRIPT='12:get:top.u2.mem[1];12:get:top.u2.mem[29];14:get:top.u0.mem[4];14:get:top.u1.mem[5];40:get:top.u2.mem[2];40:get:top.u1.mem[3];40:get:top.u0.mem[6];52:force:top.u1.mem[30]:10100101;52:force:top.u2.mem[29]:00001111;60:get:top.q1;75:release:top.u1.mem[30];75:release:top.u2.mem[29];77:get:top.u2.mem[29];96:put:top.u0.mem[31]:01010101;96:put:top.u2.mem[28]:11001100;110:scan;150:scan'
probe_modes vpi_probe top t.sv
# Default mode again with the released pages made inaccessible
NVC_RTL_ISLANDS=hier NVC_ISLAND_MEM_RELEASE=2 nvc --work=work_default -r --load=vpi_test top \
  2>&1 | grep -v -e '^\*\* Debug:' -e 'loading plugin' > prot.log
sed '1d' ref.log | diff -u - prot.log

grep -q 'get top.u2.mem\[1\] 01011010' ref.log

# The x-initialised memory was released before the client attached
NVC_RTL_ISLANDS=hier NVC_DUMP_ISLANDS=1 nvc --work=work_default -r top 2>&1 \
  | grep -a '^ISLAND_MEM' | tee mem.log
grep -q '^ISLAND_MEM: released=1 ' mem.log
