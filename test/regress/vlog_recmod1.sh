set -x

# A module which instantiates itself twice under a parameter-bounded
# condition must elaborate in time and memory proportional to its depth,
# not to the number of levels the SDF path scan can descend

cat >recmod.v <<'V'
module node #(parameter D = 0) (input a, output y);
  wire l, r;
  if (D == 0) begin : leaf
    assign y = ~a;
  end
  else begin : inner
    node #(.D(D - 1)) n0 (.a(a), .y(l));
    node #(.D(D - 1)) n1 (.a(a), .y(r));
    assign y = l ^ r;
  end
endmodule

module top;
  reg a = 1;
  wire y;
  node #(.D(6)) dut (.a(a), .y(y));
  initial begin
    #1 $display("y=%b", y);
    $finish;
  end
endmodule
V

timeout 120 nvc -a recmod.v -e top -r > out.txt 2>&1 || { cat out.txt; exit 1; }
cat out.txt
grep -q 'y=0' out.txt

# The same with a two-module cycle
cat >recmod2.v <<'V'
module pa #(parameter D = 0) (input a, output y);
  wire l, r;
  if (D == 0) assign y = a;
  else begin : g
    pb #(.D(D - 1)) c0 (.a(a), .y(l));
    pb #(.D(D - 1)) c1 (.a(a), .y(r));
    assign y = l & r;
  end
endmodule

module pb #(parameter D = 0) (input a, output y);
  wire l, r;
  if (D == 0) assign y = a;
  else begin : g
    pa #(.D(D - 1)) c0 (.a(a), .y(l));
    pa #(.D(D - 1)) c1 (.a(a), .y(r));
    assign y = l | r;
  end
endmodule

module top2;
  wire y;
  pa #(.D(6)) dut (.a(1'b1), .y(y));
  initial begin
    #1 $display("y=%b", y);
    $finish;
  end
endmodule
V

timeout 120 nvc -a recmod2.v -e top2 -r > out2.txt 2>&1 || { cat out2.txt; exit 1; }
cat out2.txt
grep -q 'y=1' out2.txt
