module unsizedcat1;
  logic [1:0] s = 2'b10;
  logic [7:0] y, z, w, v;
  int q[$];
  int a[];
  byte b4[4];
  assign y = {4'd1, (0 | s)};   // ok: an expression has a size
  assign z = {4'd1, 0};         // error
  always_comb w = {'hf, s};     // error
  initial begin
    v = {2{0}};                 // error
    v = {4'd1, 4'b0} + {s, 1};  // error
    q = {1, 2, 3};
    q = {q, 4};
    a = {5, 6};
    b4 = {1, 2, 3, 4};
    v = {s, 4'(0), 2'd0};
  end
endmodule
