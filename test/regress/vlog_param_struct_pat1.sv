// Passing a packed struct parameter or typed struct assignment pattern to a
// packed-vector parameter must preserve the pattern's struct type rather than
// re-typing it as a packed array (which fails trying to lower named struct
// field keys as array indices).
package pat_param_pkg;
  typedef struct packed {
    logic slow_clk_val;
    logic core_clk_val;
    logic io_clk_val;
    logic usb_clk_val;
    logic main_pok;
  } pwr_ast_rsp_t;

  parameter pwr_ast_rsp_t PWR_AST_RSP_DEFAULT = '{
    slow_clk_val: 1'b1,
    core_clk_val: 1'b1,
    io_clk_val: 1'b1,
    usb_clk_val: 1'b1,
    main_pok: 1'b1
  };

  parameter pwr_ast_rsp_t PWR_AST_RSP_SYNC_DEFAULT = '{
    slow_clk_val: 1'b0,
    core_clk_val: 1'b0,
    io_clk_val: 1'b0,
    usb_clk_val: 1'b0,
    main_pok: 1'b0
  };
endpackage

module pat_param_flop #(
  parameter int               Width      = 16,
  parameter logic [Width-1:0] ResetValue = '0
) (
  output logic [Width-1:0] q_o
);
  assign q_o = ResetValue;
endmodule

module vlog_param_struct_pat1;
  import pat_param_pkg::*;

  logic [4:0] q_sync, q_def, q_lit;

  pat_param_flop #(
    .Width($bits(pwr_ast_rsp_t)),
    .ResetValue(PWR_AST_RSP_SYNC_DEFAULT)
  ) u_sync (.q_o(q_sync));

  pat_param_flop #(
    .Width($bits(pwr_ast_rsp_t)),
    .ResetValue(PWR_AST_RSP_DEFAULT)
  ) u_def (.q_o(q_def));

  pat_param_flop #(
    .Width($bits(pwr_ast_rsp_t)),
    .ResetValue(pwr_ast_rsp_t'{
      slow_clk_val: 1'b1,
      core_clk_val: 1'b0,
      io_clk_val:   1'b1,
      usb_clk_val:  1'b0,
      main_pok:     1'b1
    })
  ) u_lit (.q_o(q_lit));

  initial begin
    #1;
    if (q_sync !== 5'b00000) $fatal(1, "q_sync=%b", q_sync);
    if (q_def  !== 5'b11111) $fatal(1, "q_def=%b",  q_def);
    if (q_lit  !== 5'b10101) $fatal(1, "q_lit=%b",  q_lit);
    $display("PASSED");
  end
endmodule
