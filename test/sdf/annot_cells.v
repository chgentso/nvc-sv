module sdflut (output y, input a, d, en, rst);
  assign y = a & d;
  specify
    (a => y) = (1, 2);
    if (en == 1'b1 && !rst) (d => y) = 3;
    ifnone (d => y) = 4;
    (rst *> y) = 5;
  endspecify
endmodule

module sdfreg (output q, input clk, d);
  reg r;
  assign q = r;
  always @(posedge clk) r <= d;
  specify
    (posedge clk => (q +: d)) = (6, 7);
    $setup(d, posedge clk, 1);
    $hold(posedge clk, d, 1);
    $setuphold(posedge clk, d, 1, 1);
    $width(posedge clk, 2);
  endspecify
endmodule

module sdfbus (output [3:0] o, input [3:0] i);
  assign o = i;
  specify
    (i[2] => o[2]) = 1;
    (i[3] => o[3]) = 1;
  endspecify
endmodule
