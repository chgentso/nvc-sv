// The index of a select in front of another select or a member is read by
// a continuous assignment: o follows p as well as the data
module vlog_sel_sens1;
  typedef struct packed { logic [3:0] hi; logic [3:0] lo; } pair_t;

  logic [3:0][31:0] a;
  pair_t [3:0] s;
  logic [2:0] p;
  wire [31:0] w1;
  wire [3:0] w2, w3, w4;
  wire [7:0] w5;

  assign w1[31:0] = a[p][31:0];     // part select of a bit select
  assign w2 = a[p][3:0];
  assign w3 = {a[p][2], a[p][0], 2'b10};
  assign w4 = s[p].hi;              // member of a bit select
  assign w5 = s[p][7:0];

  initial begin
    a = {32'h4, 32'h3, 32'h2, 32'h1};
    s = {8'h4f, 8'h3e, 8'h2d, 8'h1c};
    p = 0;
    #1 $display("%0d %h %h %b %h %h", p, w1, w2, w3, w4, w5);
    p = 1;
    #1 $display("%0d %h %h %b %h %h", p, w1, w2, w3, w4, w5);
    p = 3;
    #1 $display("%0d %h %h %b %h %h", p, w1, w2, w3, w4, w5);
    a[3] = 32'h5;
    #1 $display("%0d %h %h %b %h %h", p, w1, w2, w3, w4, w5);
    $finish;
  end
endmodule
