typedef struct {
  logic [7:0] a;
  bit   [3:0] b;
} pair_s;

module wave_vlog_struct2_sub #(parameter int ID = 0) (input logic clk);
  pair_s local_s;

  initial begin
    local_s.a = ID[7:0];
    local_s.b = ID[3:0];
  end

  always @(posedge clk) begin
    local_s.a = local_s.a + 8'd1;
  end
endmodule

module wave_vlog_struct2;
  logic  clk = 0;
  pair_s arr1[3];
  pair_s arr2[2][2];

  genvar g;
  generate
    for (g = 0; g < 2; g = g + 1) begin : gen
      wave_vlog_struct2_sub #(.ID(g + 1)) u (.clk(clk));
    end
  endgenerate

  initial begin
    arr1[0] = '{ a: 8'h10, b: 4'h1 };
    arr1[1] = '{ a: 8'h20, b: 4'h2 };
    arr1[2] = '{ a: 8'h30, b: 4'h3 };

    arr2[0][0] = '{ a: 8'ha0, b: 4'h0 };
    arr2[0][1] = '{ a: 8'ha1, b: 4'h1 };
    arr2[1][0] = '{ a: 8'hb0, b: 4'h2 };
    arr2[1][1] = '{ a: 8'hb1, b: 4'h3 };

    #5 clk = 1;
    arr1[1].a    = 8'h25;
    arr2[1][0].b = 4'h9;

    #5 clk = 0;
    #5 clk = 1;
    arr1[2].b    = 4'hf;
    #1 $finish;
  end
endmodule
