// A ?: with a packed structure and a wider vector has the larger width
// (IEEE 1800-2023 11.6.1)
module vlog_condstruct1;
  typedef struct packed { logic [2:0] a; logic [1:0] b; } st_t;
  st_t s = 5'b10101, t = 5'b01010;
  logic [6:0] r = 7'b1111111;
  logic c = 1'b0;
  logic [6:0] y;
  logic [7:0] z;
  assign y = c ? s : r;
  assign z = {c ? s : r, 1'b0};
  initial begin
    #1;
    $display("%b %b %0d", c ? s : r, {c ? s : r, 1'b0}, $bits(c ? s : r));
    $display("%b %b", y, z);
    $display("%b %0d", c ? s : t, $bits(c ? s : t));
    $finish;
  end
endmodule
