module vlog_signx1;
  logic [7:0] a, b, e, f, g;
  logic signed [7:0] s, t;
  logic [50:0] w;
  logic signed [2:0] sx = 3'b1xx;
  localparam [7:0] P = 3'sb1xx & 8'hff;
  assign w = (3'sb1xx & 21'bxxxxxxxxxxxxxxxxxxxxx);
  initial begin
    #1;
    a = 3'sb100 & 8'hff;
    b = 3'sb1xx & 8'hff;
    e = 3'sb1z0 | 8'h00;
    f = 3'sb1zz & 8'hff;
    g = 3'sb1xx;
    s = 3'sb1xx;
    t = 3'sb1z0 + 8'sh00;
    $display("%b %b %b %b", a, b, e, sx & 8'hff);
    $display("%b %b %b %b %b", f, g, s, t, P);
    $display("%b", w);
  end
endmodule
