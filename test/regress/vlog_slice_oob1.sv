// A slice partly or wholly outside an unpacked array reads the value of a
// nonexistent entry (1800-2017 section 7.4.6) and a write outside does
// nothing
module vlog_slice_oob1;
  localparam int A3 [2:0] = '{4, 5, 6};
  localparam int B [2] = A3[3:2];
  localparam int C [2] = A3[1:0];
  localparam int D [2] = A3[5:4];

  class c;
    int v [2:0];
    function void run(int i);
      int w [1:0];
      v = '{1, 2, 3};
      w = v[i+:2];
      $display("c %0d %0d", w[1], w[0]);
    endfunction
  endclass

  function automatic void f(int i);
    logic [3:0] a [2:0] = '{4'h1, 4'h2, 4'h3};
    logic [3:0] b [1:0];
    b = a[i+:2];
    $display("f %h %h", b[1], b[0]);
  endfunction

  int v [2:0] = '{1, 2, 3};
  int w [1:0];
  int i;
  c o;

  initial begin
    $display("%0d %0d %0d %0d %0d %0d", B[0], B[1], C[0], C[1], D[0], D[1]);
    w = v[3:2];
    $display("%0d %0d", w[1], w[0]);
    i = -1;
    w = v[i+:2];
    $display("%0d %0d", w[1], w[0]);
    v[3:2] = '{7, 8};
    $display("%0d %0d %0d", v[2], v[1], v[0]);
    i = 2;
    v[i+:2] = '{11, 12};
    $display("%0d %0d %0d", v[2], v[1], v[0]);
    o = new;
    o.run(2);
    o.run(-1);
    o.run(1);
    f(2);
    f(-1);
    f(0);
    $display("PASSED");
  end
endmodule
