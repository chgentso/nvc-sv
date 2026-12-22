module wavevlogport6_drv #(parameter int W = 2) (
   input  logic         clk,
   input  logic [W-1:0] din,
   output logic [W-1:0] dout
);
   always_ff @(posedge clk) dout <= din;
endmodule

module wavevlogport6_wrap #(parameter int W = 2) (
   input  logic         clk,
   input  logic [W-1:0] din,
   output logic [W-1:0] dout
);
   wavevlogport6_drv #(W) inner(.clk(clk), .din(din), .dout(dout));
endmodule

module wavevlogport6_sink #(parameter int W = 1) (
   input  logic         clk,
   input  logic [W-1:0] in,
   output logic [W-1:0] out
);
   always_ff @(posedge clk) out <= in;
endmodule

module wavevlogport6;
   logic clk = 0;
   logic [3:0][3:0][1:0] arr3;
   logic [0:1][0:2][0:1] arr3a;
   logic [1:0][1:0][1:0][3:0] arr4;
   logic [1:0] m_in;
   logic [3:0] mid_out[2];
   logic [0:0] bit_out[2];
   logic [1:0] part_out[2];
   logic [1:0] a3a_out[2];
   logic [3:0] p4_out[2];
   logic [1:0] p4s_out[2];

   always #5 clk = ~clk;

   for (genvar i = 0; i < 2; i++) begin : bank
      for (genvar j = 0; j < 2; j++) begin : slot
         logic [1:0] d;
         assign d = m_in ^ {i[0], j[0]};
         wavevlogport6_wrap #(2) u(.clk(clk), .din(d), .dout(arr3[i][j]));
      end
      wavevlogport6_sink #(4) smid(.clk(clk), .in(arr3[i][1:0]),
                                   .out(mid_out[i]));
      wavevlogport6_sink #(1) sbit(.clk(clk), .in(arr3[i][1][1]),
                                   .out(bit_out[i]));
      wavevlogport6_sink #(2) sprt(.clk(clk), .in(arr3[i][0][1:0]),
                                   .out(part_out[i]));
      wavevlogport6_wrap #(2) uasc(.clk(clk), .din(m_in + i[1:0]),
                                   .dout(arr3a[i][1]));
      wavevlogport6_sink #(2) sasc(.clk(clk), .in(arr3a[i][1]),
                                   .out(a3a_out[i]));
      wavevlogport6_wrap #(4) u4(.clk(clk), .din({m_in, i[0], ~i[0]}),
                                 .dout(arr4[i][1][0]));
      wavevlogport6_sink #(4) s4(.clk(clk), .in(arr4[i][1][0]),
                                 .out(p4_out[i]));
      wavevlogport6_sink #(2) s4s(.clk(clk), .in(arr4[i][1][0][2:1]),
                                  .out(p4s_out[i]));
   end

   // Ensure unused slices have deterministic values
   assign arr3[3] = 8'h5a;
   assign arr3[2] = 8'hc3;
   assign arr3a[0][0] = 2'b01;
   assign arr3a[0][2] = 2'b10;
   assign arr3a[1][0] = 2'b11;
   assign arr3a[1][2] = 2'b00;
   assign arr4[0][0] = 8'h12;
   assign arr4[1][0] = 8'h34;
   assign arr4[0][1][1] = 4'h5;
   assign arr4[1][1][1] = 4'h6;

   initial begin
      m_in = 2'b00;
      repeat (3) begin
         @(posedge clk);
         m_in <= m_in + 2'b01;
      end
      @(posedge clk);
      #1 $display("arr3=%b arr3a=%b arr4=%b", arr3[1][0], arr3a[1][1],
                  arr4[1][1][0]);
      $finish;
   end
endmodule
