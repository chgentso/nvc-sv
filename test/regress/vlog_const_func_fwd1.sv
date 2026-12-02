package vlog_const_func_fwd1_pkg;
  localparam int MAX_CH = 16;

  function automatic int calc_width(
    input [MAX_CH*8-1:0] mode,
    input int count
  );
    if (mode == "wide")
      calc_width = scaled_width(count);
    else
      calc_width = base_width(mode);
  endfunction

  function automatic int scaled_width(input int count);
    scaled_width = count * base_width("wide");
  endfunction

  function automatic int base_width(input [MAX_CH*8-1:0] mode);
    if (mode == "wide")
      base_width = 12;
    else
      base_width = 4;
  endfunction
endpackage

module vlog_const_func_fwd1_sub #(
  parameter MODE = "wide",
  parameter int COUNT = 1,
  parameter int BIAS = 10
) (
  output logic [vlog_const_func_fwd1_pkg::calc_width(MODE, COUNT)-1:0] bus
);
  localparam int W = $bits(bus);
  localparam int ADJ = add_bias(COUNT);

  function automatic int add_bias(input int x);
    add_bias = helper_bias(x);
  endfunction

  function automatic int helper_bias(input int x);
    helper_bias = x + BIAS;
  endfunction

  assign bus = '0;
endmodule

module vlog_const_func_fwd1;
  localparam int EVEN6 = is_even(6);
  localparam int EVEN7 = is_even(7);

  function automatic int is_even(input int n);
    if (n == 0)
      is_even = 1;
    else
      is_even = is_odd(n - 1);
  endfunction

  function automatic int is_odd(input int n);
    if (n == 0)
      is_odd = 0;
    else
      is_odd = is_even(n - 1);
  endfunction

  wire [35:0] w_bus;
  wire [3:0]  n_bus;

  vlog_const_func_fwd1_sub #(.MODE("wide"), .COUNT(3), .BIAS(20)) u_wide (.bus(w_bus));
  vlog_const_func_fwd1_sub #(.MODE("thin"), .COUNT(3), .BIAS(5))  u_thin (.bus(n_bus));

  initial begin
    if (u_wide.W !== 36 || u_thin.W !== 4) begin
      $display("FAILED: widths %0d %0d", u_wide.W, u_thin.W);
      $finish;
    end
    if (u_wide.ADJ !== 23 || u_thin.ADJ !== 8) begin
      $display("FAILED: adj %0d %0d", u_wide.ADJ, u_thin.ADJ);
      $finish;
    end
    if (EVEN6 !== 1 || EVEN7 !== 0) begin
      $display("FAILED: parity %0d %0d", EVEN6, EVEN7);
      $finish;
    end
    $display("PASSED");
  end
endmodule
