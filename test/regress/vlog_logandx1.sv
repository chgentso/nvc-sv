// x && y is x unless one operand is known false (IEEE 1800-2023 11.4.7)
module vlog_logandx1;
  logic       x1 = 1'bx;
  logic [3:0] a = 4'bxxxx;
  logic [3:0] q = 4'bxxxx, r = 4'bxxxx;
  logic [3:0] z = 4'b0000, o = 4'b0010;
  int calls = 0;
  function automatic logic [3:0] f(logic [3:0] v);
    calls++;
    return v;
  endfunction
  logic w1, w2, w3;
  assign w1 = x1 && {q, r};
  assign w2 = x1 && {o, r};
  assign w3 = z && {q, r};
  initial begin
    #1;
    $display("%b %b %b %b", x1 && {q, r}, a && {q, r}, a && q, x1 || {q, r});
    $display("%b %b %b", x1 && {o, z}, x1 && {z, z}, z && {q, r});
    $display("%b %b %b", w1, w2, w3);
    $display("%b %b %b %0d", x1 && f(o), x1 && f(z), z && f(o), calls);
    $display("%b %b %0d", x1 || f(o), o || f(z), calls);
    $finish;
  end
endmodule
