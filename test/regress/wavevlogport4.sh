set -xe

# Ports connected to a select of a net whose index is a genvar or parameter
# expression (bit select, constant range, base +: width and base -: width,
# declared descending and ascending) are dumped as aliases of the slice of
# the connected net, as is a constant element of an unpacked array of nets,
# with the same signals and values in every engine.

cat >wavevlogport4.sv <<'EOS'
module wavevlogport4_sub(input clk, input en, output reg [3:0] q, output reg b,
                         output [1:0] h);
  always @(posedge clk) begin
    if (en) q <= q + 1;
    b <= ~b;
  end
  assign h = q[1:0];
  initial begin q = 0; b = 0; end
endmodule

module wavevlogport4;
  parameter P = 3;
  reg clk = 0, a = 1, c = 1;
  wire [15:0] bus;
  wire [3:0] bits;
  wire [11:4] dbus;
  wire [0:7] ubus;
  wire [7:0] hb;
  wire [3:0] pq, nq;
  wire pb, nb;
  wire [3:0] ua [0:3];

  // Genvar dependent selects
  genvar i;
  generate
    for (i = 0; i < 4; i = i + 1) begin : g
      localparam LP = i * 2;
      wavevlogport4_sub u(.clk(clk), .en(a & c), .q(bus[4*i+:4]),
                          .b(bits[i]), .h(hb[LP+:2]));
    end
  endgenerate

  // Parameter bases, +: and -:, descending and ascending declarations
  wavevlogport4_sub v0(.clk(clk), .en(1'b1), .q(dbus[P+5-:4]), .b(pb),
                       .h());
  wavevlogport4_sub v1(.clk(clk), .en(1'b1), .q(ubus[P+:4]), .b(nb),
                       .h());
  wavevlogport4_sub v2(.clk(clk), .en(1'b1), .q(pq), .b(), .h());
  wavevlogport4_sub v4(.clk(clk), .en(1'b1), .q(ua[P-2]), .b(), .h());
  wavevlogport4_sub v3(.clk(clk), .en(1'b1), .q(nq[P:0]), .b(), .h());

  initial begin
    repeat (6) #5 clk = ~clk;
    $finish;
  end
endmodule
EOS

run() {
   name=$1; shift
   env "$@" nvc -a wavevlogport4.sv -e wavevlogport4 -r --wave=$name.fst \
       2>$name.err
   fstdump $name.fst | sed '/^\$date/,/^\$end/d' | sort > $name.dump
}

run auto NVC_RTL_ISLANDS=hier
run isl NVC_RTL_ISLANDS=hier NVC_SV_ENGINE=islands
run fast NVC_RTL_ISLANDS=hier NVC_SV_ENGINE=fast
run off NVC_RTL_ISLANDS=off
run full NVC_ACCESS=full

diff -u auto.dump isl.dump
diff -u auto.dump fast.dump
diff -u auto.dump off.dump
diff -u auto.dump full.dump

for i in 0 1 2 3; do
   grep -q "#0 wavevlogport4\.g\[$i\]\.u\.q\[3:0\] 0000" auto.dump
   grep -q "#0 wavevlogport4\.g\[$i\]\.u\.b 0" auto.dump
   grep -q "wavevlogport4\.g\[$i\]\.u\.h\[1:0\] 11" auto.dump
done
for v in v0.q v1.q v3.q v4.q; do
   grep -q "#0 wavevlogport4\.$v\[3:0\] 0000" auto.dump
done
for v in v0.b v1.b v2.q\\[3:0\\]; do
   grep -q "wavevlogport4\.$v is aliased" auto.dump
done

# The nets show the counts of the instances
grep -q 'wavevlogport4\.bus\[15:0\] 0011001100110011' auto.dump
grep -q 'wavevlogport4\.dbus\[11:4\] zzz0011z' auto.dump
grep -q 'wavevlogport4\.ubus\[0:7\] zzz0011z' auto.dump
grep -q '#25000000 wavevlogport4\.v4\.q\[3:0\] 0011' auto.dump
grep -q 'wavevlogport4\.hb\[7:0\] 11111111' auto.dump
