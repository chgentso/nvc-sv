set -xe

# The modules found for the instances of a design are remembered while it
# is elaborated: a module analysed again must be the one the next
# elaboration finds

cat > cell1.sv <<'EOS'
module nl_cell_c (input a, output y);
  assign y = ~a;
endmodule
EOS

cat > cell2.sv <<'EOS'
module nl_cell_c (input a, output y);
  assign y = a;
endmodule
EOS

cat > top.sv <<'EOS'
module nl_cell_top;
  reg a = 1'b1;
  wire [7:0] y;
  genvar g;
  for (g = 0; g < 8; g = g + 1) begin : c
    nl_cell_c u (.a(a), .y(y[g]));
  end
  initial begin
    #1 $display("y=%b", y);
    $finish;
  end
endmodule
EOS

nvc -a cell1.sv top.sv -e nl_cell_top -r 2>&1 | grep '^y=' > r1.txt
nvc -a cell2.sv top.sv -e nl_cell_top -r 2>&1 | grep '^y=' > r2.txt
echo "y=00000000" | diff -u - r1.txt
echo "y=11111111" | diff -u - r2.txt
