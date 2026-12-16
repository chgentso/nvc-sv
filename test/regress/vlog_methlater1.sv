// A method call on the result of a function declared later in the module
module vlog_methlater1;
  typedef enum { RED, GREEN, BLUE } colour_t;

  initial begin
    $display("%s", pick().name());
    $display("%s", pick().next().name());
    $display("PASSED");
  end

  function colour_t pick();
    return GREEN;
  endfunction
endmodule
