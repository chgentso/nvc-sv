module r20320_vpi;
  logic        v1   = 1'b1;
  logic [4:0]  v5   = 5'h1f;
  logic [6:0]  v7   = 7'h7a;
  logic [7:0]  v8   = 8'h41;
  logic [8:0]  v9   = 9'h1ab;
  logic [11:0] v12  = 12'habc;
  logic signed [11:0] vs12 = -12'sd1;
  logic [15:0] v16  = 16'h1234;
  logic [16:0] v17  = 17'h1abcd;
  logic [23:0] v24  = 24'h123456;
  logic [24:0] v25  = 25'h1abcdef;
  logic [32:0] v33  = 33'h1_23456789;
  logic [64:0] v65  = 65'h1_11223344_55667788;

  initial #1 $finish;
endmodule
