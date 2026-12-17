// IEEE 1800-2017 14.3: a clocking signal has the type of the signal it
// names, so an unpacked array is sampled and driven as a whole

interface svclkarr1_if (input logic clk);
  logic [3:0] a [2];
  logic [3:0] b [2];
  int c [3];
  clocking cb @(posedge clk);
    input a;
    output b;
    inout c;
  endclocking
endinterface

module svclkarr1;
  logic clk = 0;
  svclkarr1_if i (clk);

  always #5 clk = ~clk;

  initial begin
    i.a = '{4'h1, 4'h2};
    i.c = '{10, 20, 30};
    @(i.cb);
    // Sampled before the edge, changed after it
    i.a = '{4'h5, 4'h6};
    $display("t=%0t a=%h %h c=%0d %0d %0d", $time, i.cb.a[0], i.cb.a[1],
             i.cb.c[0], i.cb.c[1], i.cb.c[2]);
    i.cb.b <= '{4'h3, 4'h4};
    i.cb.c <= '{7, 8, 9};
    @(i.cb);
    $display("t=%0t a=%h %h b=%h %h c=%0d %0d %0d", $time, i.cb.a[0],
             i.cb.a[1], i.b[0], i.b[1], i.c[0], i.c[1], i.c[2]);
    @(i.cb);
    $display("t=%0t c=%0d %0d %0d", $time, i.cb.c[0], i.cb.c[1], i.cb.c[2]);
    $finish;
  end
endmodule
