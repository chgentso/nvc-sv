// An unpacked array port connected to a hierarchical name or another
// expression which is not a simple name: every element is passed on

interface svportarrhier1_if;
  logic [7:0] din [2];
  logic [7:0] dout [2];
  for (genvar i = 0; i < 2; i++) begin : g
    assign dout[i] = din[i];
  end
endinterface

module svportarrhier1_holder;
  logic [7:0] arr [3];
  logic [7:0] res [2];
endmodule

module svportarrhier1_sub (input logic [7:0] rd [2], input bit [3:0] bi [3],
                           input logic [7:0] sel [2],
                           output logic [7:0] q [5], output logic [7:0] oa [2]);
  assign q[0] = rd[0];
  assign q[1] = rd[1];
  assign q[2] = {bi[0], bi[2]};
  assign q[3] = sel[0];
  assign q[4] = sel[1];
  assign oa[0] = rd[1] + 8'd1;
  assign oa[1] = rd[0] + 8'd1;
endmodule

module svportarrhier1;
  logic [7:0] q [5];
  logic [7:0] a [2], b [2];
  bit [3:0] bits [3];
  bit s = 1;
  svportarrhier1_if i ();
  svportarrhier1_holder h ();
  svportarrhier1_sub u (.rd(i.dout), .bi(bits), .sel(s ? a : b), .q(q),
                        .oa(h.res));

  initial begin
    i.din[0] = 8'h11; i.din[1] = 8'h22;
    bits = '{4'h1, 4'h2, 4'h3};
    a = '{8'h33, 8'h44}; b = '{8'h55, 8'h66};
    #1 $display("%h %h %h %h %h res=%h %h", q[0], q[1], q[2], q[3], q[4],
                h.res[0], h.res[1]);
    i.din[1] = 8'h7x;
    s = 0;
    #1 $display("%h %h %h %h %h res=%h %h", q[0], q[1], q[2], q[3], q[4],
                h.res[0], h.res[1]);
  end
endmodule
