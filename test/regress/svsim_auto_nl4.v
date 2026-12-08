`timescale 1ns/1ps
// Many tiny cells beside one large module of RTL: the instances are mostly
// cells but the processes are not, so this is no netlist
module nl4_cell (output q, input a, b);
  assign q = a ^ b;
endmodule

module nl4_big (output [31:0] y, input [7:0] a, b, c);
  assign y[0] = a[0] & b[0];
  assign y[1] = a[1] ^ (b[3] & c[5]) ^ y[0];
  assign y[2] = a[2] ^ (b[6] & c[2]) ^ y[1];
  assign y[3] = a[3] ^ (b[1] & c[7]) ^ y[2];
  assign y[4] = a[4] ^ (b[4] & c[4]) ^ y[3];
  assign y[5] = a[5] ^ (b[7] & c[1]) ^ y[4];
  assign y[6] = a[6] ^ (b[2] & c[6]) ^ y[5];
  assign y[7] = a[7] ^ (b[5] & c[3]) ^ y[6];
  assign y[8] = a[0] ^ (b[0] & c[0]) ^ y[7];
  assign y[9] = a[1] ^ (b[3] & c[5]) ^ y[8];
  assign y[10] = a[2] ^ (b[6] & c[2]) ^ y[9];
  assign y[11] = a[3] ^ (b[1] & c[7]) ^ y[10];
  assign y[12] = a[4] ^ (b[4] & c[4]) ^ y[11];
  assign y[13] = a[5] ^ (b[7] & c[1]) ^ y[12];
  assign y[14] = a[6] ^ (b[2] & c[6]) ^ y[13];
  assign y[15] = a[7] ^ (b[5] & c[3]) ^ y[14];
  assign y[16] = a[0] ^ (b[0] & c[0]) ^ y[15];
  assign y[17] = a[1] ^ (b[3] & c[5]) ^ y[16];
  assign y[18] = a[2] ^ (b[6] & c[2]) ^ y[17];
  assign y[19] = a[3] ^ (b[1] & c[7]) ^ y[18];
  assign y[20] = a[4] ^ (b[4] & c[4]) ^ y[19];
  assign y[21] = a[5] ^ (b[7] & c[1]) ^ y[20];
  assign y[22] = a[6] ^ (b[2] & c[6]) ^ y[21];
  assign y[23] = a[7] ^ (b[5] & c[3]) ^ y[22];
  assign y[24] = a[0] ^ (b[0] & c[0]) ^ y[23];
  assign y[25] = a[1] ^ (b[3] & c[5]) ^ y[24];
  assign y[26] = a[2] ^ (b[6] & c[2]) ^ y[25];
  assign y[27] = a[3] ^ (b[1] & c[7]) ^ y[26];
  assign y[28] = a[4] ^ (b[4] & c[4]) ^ y[27];
  assign y[29] = a[5] ^ (b[7] & c[1]) ^ y[28];
  assign y[30] = a[6] ^ (b[2] & c[6]) ^ y[29];
  assign y[31] = a[7] ^ (b[5] & c[3]) ^ y[30];
endmodule

module svsim_auto_nl4_dut (input [7:0] a, b, c, output [7:0] q, output [31:0] y);
  nl4_cell u0 (q[0], a[0], b[0]);
  nl4_cell u1 (q[1], a[1], b[1]);
  nl4_cell u2 (q[2], a[2], b[2]);
  nl4_cell u3 (q[3], a[3], b[3]);
  nl4_cell u4 (q[4], a[4], b[4]);
  nl4_cell u5 (q[5], a[5], b[5]);
  nl4_cell u6 (q[6], a[6], b[6]);
  nl4_cell u7 (q[7], a[7], b[7]);
  nl4_big big (y, a, b, c);
endmodule

module svsim_auto_nl4;
  reg [7:0] a = 8'h3c, b = 8'ha5, c = 8'h0f;
  wire [7:0] q;
  wire [31:0] y;
  integer i;
  svsim_auto_nl4_dut dut (a, b, c, q, y);
  initial begin
    for (i = 0; i < 6; i = i + 1) begin
      #1 $display("t=%0t q=%b", $time, q);
      a = a * 5 + 8'h11; b = b + 8'h33; c = {c[6:0], c[7] ^ c[3]};
    end
    $finish;
  end
endmodule
