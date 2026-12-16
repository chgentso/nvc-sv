module cmpb_withstatic1;
  int q[$] = '{1, 2, 3};
  function automatic int f();
    static int found[$] = q.find_index(x) with (x <= 2);
    return found.size();
  endfunction
  initial $display("%0d", f());
endmodule
