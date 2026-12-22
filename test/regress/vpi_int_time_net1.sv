`timescale 1ns/1ns

module sub (
  input  integer     i_int,
  input  time        i_time,
  input  var integer iv_int,
  output integer     o_int
);
  wire integer w_int  = -42;
  wire time    w_time = 64'h00000003_00000009;
  wire [7:0]   w_vec  = 8'hA5;

  assign o_int = i_int;
endmodule

module vpi_int_time_net1;
  integer      drv_int;
  time         drv_time;
  integer      drv_vint;
  wire integer obs_int;

  sub u_sub (
    .i_int  (drv_int),
    .i_time (drv_time),
    .iv_int (drv_vint),
    .o_int  (obs_int)
  );

  initial begin
    drv_int  = -123;
    drv_time = 64'h00000002_00000005;
    drv_vint = 77;
    #2;
  end
endmodule
