set -xe

# An indexed part-select write to an island signal that is partly out of
# range writes the bits in range only (blocking in a comb block, also with
# a value narrower than the select, and non-blocking in a flip-flop), as
# without islands.

cat >ipsel1.sv <<'EOF2'
module ipsel1_dut (input logic clk, input logic [4:0] k, input logic [7:0] v,
                   input logic [2:0] w, output logic [15:0] s,
                   output logic [7:0] t, output logic [15:0] r);
  always_comb begin
    s = 16'h0000;
    s[k +: 8] = v;
  end
  always_comb begin
    t = 8'b10110001;
    t[k[3:0] +: 6] = w;      // Zero-extended to the select width
  end
  always_ff @(posedge clk) r[k +: 8] <= v;
endmodule

module ipsel1;
  logic clk = 0;
  logic [4:0] k;
  logic [7:0] v;
  logic [2:0] w = 3'b001;
  wire [15:0] s, r;
  wire [7:0] t;
  ipsel1_dut u (.*);
  initial begin
    for (int i = 0; i < 24; i += 3) begin
      k = i; v = 8'h5a ^ i;
      #1 clk = 1; #1 clk = 0;
      $display("k=%0d s=%b t=%b r=%b", k, s, t, r);
    end
    k = 5'bx; #1 clk = 1; #1 clk = 0;
    $display("k=x s=%b t=%b r=%b", s, t, r);
    $finish;
  end
endmodule
EOF2

NVC_RTL_ISLANDS=off nvc --work=woff -a ipsel1.sv -e ipsel1 -r >off.txt 2>&1
nvc --work=won -a ipsel1.sv -e ipsel1 -r >def.txt 2>&1
nvc --work=won -r --no-island-fast ipsel1 >nofast.txt 2>&1
NVC_ISLAND_SPEC=0 nvc --work=w0 -a ipsel1.sv -e ipsel1 -r >spec0.txt 2>&1
grep -q '^k=12 s=0110000000000000 t=10110001 r=0110011100001010' off.txt
sed -i '/^\*\* Debug: /d' off.txt def.txt   # debug builds only: JIT code footprint
diff -u off.txt def.txt
sed -i '/^\*\* Debug: /d' off.txt nofast.txt   # debug builds only: JIT code footprint
diff -u off.txt nofast.txt
sed -i '/^\*\* Debug: /d' off.txt spec0.txt   # debug builds only: JIT code footprint
diff -u off.txt spec0.txt
