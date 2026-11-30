// An always_comb block that reads a variable it writes (the default store
// to a part select makes y an early read) and is the last combinational
// cone of its body settles when its writes end with the values they had

module svsim_self1;
  logic [3:0] sel;
  logic [7:0] tab[4];
  logic [7:0] y;

  initial for (int j = 0; j < 4; j++) tab[j] = 8'(j * 17);

  always_comb begin
    y[7:0] = 0;
    for (int j = 0; j < 4; j++)
      y |= {8{sel == 4'(j)}} & tab[j];
  end

  initial begin
    sel = 1;
    #1 $display("%0t y=%h", $time, y);
    sel = 3;
    #1 $display("%0t y=%h", $time, y);
    $finish;
  end
endmodule
