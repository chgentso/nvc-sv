// Output, inout and ref arguments of a function called by a
// combinational process are writes of the process: v and r are written
// only through arguments

module vlog_island_fout1;
  int s, v, w, r;

  function automatic bit f_out(input int s, output int v);
    v = s * 2;
    return s > 0;
  endfunction

  function automatic void f_inout(input int s, inout int x);
    x = x + s;
  endfunction

  always_comb begin
    if (f_out(s, v)) w = 1; else w = 2;
  end

  always_comb begin
    r = s;
    f_inout(5, r);
  end

  initial begin
    #1 s = 3;
    #1 $display("%0t v=%0d w=%0d r=%0d", $time, v, w, r);
    if (v !== 6 || w !== 1 || r !== 8) $display("FAILED");
    s = -4;
    #1 $display("%0t v=%0d w=%0d r=%0d", $time, v, w, r);
    if (v !== -8 || w !== 2 || r !== 1) $display("FAILED");
    $finish;
  end
endmodule
