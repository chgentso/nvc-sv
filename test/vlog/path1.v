module path1(input a, b, clk, output y, z, output [1:0] q);
  integer tf2 = 7;
  specparam tp = 1:2:3;
  specify
    specparam tr = 4, tf = 5;
    (a => y) = 3;
    (a, b *> y, z) = (tr, tf);
    (b +=> z) = (1, 2, 3);
    if (a) (b => y) = (1, 2, 3, 4, 5, 6);
    ifnone (b => y) = (1, 2, 3, 4, 5, 6, 7, 8, 9, 10, 11, 12);
    (posedge clk => (q[0] : a)) = (tp, tp);
    (negedge clk *> (q +: a)) = tr;
    (a => y) = (1, 2, 3, 4);              // 4 values
    (a => y) = tf2;                       // Not a constant
    (a => y) = 1 + a;                     // Not a constant
    specparam PATHPULSE$ = 0.5;
    specparam PATHPULSE$a$y = (0.1, 0.2);
  endspecify
  wire y, z;
  assign y = a, z = b;
endmodule
