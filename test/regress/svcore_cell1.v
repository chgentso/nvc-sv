// Cell models on the --sv-engine=core path: arrays of gate instances
// (IEEE 1800-2017 28.3.5) and a table held in a variable that only its
// initialiser writes, read with x and z in the index.
module svcore_cell1_lut #(parameter [7:0] INIT = 8'h00)
  (input I0, I1, I2, output O);
  reg [7:0] tab = INIT;
  reg o_r;
  assign O = o_r;
  always @(I0 or I1 or I2)
    if (^{I2, I1, I0} === 1'b0 || ^{I2, I1, I0} === 1'b1)
      o_r = tab[{I2, I1, I0}];
    else if (~(|tab) || &tab)
      o_r = tab[0];
    else
      o_r = 1'bx;
endmodule
module svcore_cell1_dut (input [3:0] v, output [3:0] y, output [1:0] q,
                         output l1, l2, l3);
  buf b[3:0] (y, v);
  nand n[1:0] (q, v[1:0], v[3:2]);
  svcore_cell1_lut #(8'hca) u1 (v[0], v[1], v[2], l1);
  svcore_cell1_lut #(8'hff) u2 (v[1], v[2], v[3], l2);
  svcore_cell1_lut #(8'h96) u3 (l1, q[0], v[3], l3);
endmodule
module svcore_cell1;
  reg [3:0] v; wire [3:0] y; wire [1:0] q; wire l1, l2, l3;
  svcore_cell1_dut d (v, y, q, l1, l2, l3);
  integer i;
  initial begin
    for (i = 0; i < 81; i = i + 1) begin
      case (i % 3) 0: v[0] = 0; 1: v[0] = 1; 2: v[0] = 1'bx; endcase
      case ((i/3) % 3) 0: v[1] = 0; 1: v[1] = 1; 2: v[1] = 1'bz; endcase
      case ((i/9) % 3) 0: v[2] = 0; 1: v[2] = 1; 2: v[2] = 1'bx; endcase
      v[3] = (i/27) % 3 == 2 ? 1'bx : (i/27) % 3;
      #1 $display("%b %b %b %b%b%b", v, y, q, l1, l2, l3);
    end
  end
endmodule
