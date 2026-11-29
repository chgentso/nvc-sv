// A value written to an element of an unpacked array of a two-state type
// has its X and Z bits replaced with zero, as for a two-state variable
module vlog_bit_array_x1;
  bit [3:0] m [0:2];
  bit [5:0] n [0:1];
  int ia [2];
  bit b1 [0:1];
  byte bm [0:1][0:1];
  logic [3:0] l;
  bit [3:0] mm [0:3];
  logic [5:0] x6 = 'x;
  logic clk = 0;
  logic [1:0] i = 0;
  task automatic wr(output bit [3:0] o); o = 4'bx1z0; endtask
  always_ff @(posedge clk) mm[i] <= 4'bxx10;
  initial begin
    {m[0], l} = 8'bx1x0_zz10;           $display("A %b %b", m[0], l);
    m[1][2:1] = 2'bxx; m[1][0] = 1'bz;  $display("B %b", m[1]);
    m = '{default: 4'bz1x0};            $display("C %b %b %b", m[0], m[1], m[2]);
    ia[1] = 'x;                         $display("D %b", ia[1]);
    bm[1][0] = 8'hxz;                   $display("E %b", bm[1][0]);
    wr(m[2]);                           $display("F %b", m[2]);
    b1[1] = 1'bx;                       $display("G %b", b1[1]);
    n[i] <= 6'bx;      #1               $display("H %b", n[0]);
    n[1] = x6;                          $display("I %b", n[1]);
    n[0] <= 40'bx;     #1               $display("J %b", n[0]);
    {l, m[1]} <= 8'b1x1x_x1x1;
    #1 $display("K %b %b", l, m[1]);
    #1 clk = 1;
    #1 $display("L %b", mm[0]);
  end
endmodule
