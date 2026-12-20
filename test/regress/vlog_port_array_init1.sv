// Default assignment-pattern initializers on ANSI unpacked array module ports
module sub_port_arr (
  input  logic [15:0] x[0:1] = '{16'h1111, 16'h2222},
  output logic [15:0] y[0:1] = '{16'h3333, 16'h4444}
);
  initial begin
    #1;
    if (x[0] !== 16'h1111 || x[1] !== 16'h2222
        || y[0] !== 16'h3333 || y[1] !== 16'h4444)
      $fatal(1, "mismatch: %h %h %h %h", x[0], x[1], y[0], y[1]);
    $display("PASSED");
  end
endmodule

module vlog_port_array_init1;
  sub_port_arr u ();
endmodule
