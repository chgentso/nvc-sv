module dead_branch_part #(
  parameter int S_OFF = 2,
  parameter int M_OFF = 2
) (
  input  logic [7:0] addr,
  output logic [3:0] y_if,
  output logic [3:0] y_uif,
  output logic [3:0] y_case,
  output logic [3:0] y_fn,
  output logic [3:0] y_tern
);
  localparam int SEG = (M_OFF == S_OFF) ? 1 : 2;
  localparam int EXPAND = (M_OFF > S_OFF) ? 1 : 0;

  function automatic logic [3:0] pick(input logic [7:0] a);
    if (SEG == 1)
      pick = a[3:0];
    else if (EXPAND)
      pick = a[M_OFF-1:S_OFF];
    else
      pick = a[S_OFF-1:M_OFF];
  endfunction

  always @* begin
    if (SEG == 1)
      y_if = addr[3:0];
    else if (EXPAND)
      y_if = addr[M_OFF-1:S_OFF];
    else
      y_if = addr[S_OFF-1:M_OFF];
  end

  always @* begin
    unique if (SEG == 1)
      y_uif = addr[3:0];
    else if (EXPAND)
      y_uif = addr[M_OFF-1:S_OFF];
    else
      y_uif = addr[S_OFF-1:M_OFF];
  end

  always @* begin
    case (SEG)
      1:       y_case = addr[3:0];
      default: y_case = EXPAND ? addr[M_OFF-1:S_OFF] : addr[S_OFF-1:M_OFF];
    endcase
  end

  assign y_fn   = pick(addr);
  assign y_tern = EXPAND ? addr[M_OFF-1:S_OFF] : addr[3:0];
endmodule

module vlog_part_select_param2;
  logic [7:0] addr;
  logic [3:0] eq_if, eq_uif, eq_case, eq_fn, eq_tern;
  logic [3:0] ex_if, ex_uif, ex_case, ex_fn, ex_tern;

  // M_OFF == S_OFF == 2 => M_OFF-1:S_OFF is [1:2] in dead branches only
  dead_branch_part #(.S_OFF(2), .M_OFF(2)) u_eq (
    .addr(addr), .y_if(eq_if), .y_uif(eq_uif),
    .y_case(eq_case), .y_fn(eq_fn), .y_tern(eq_tern)
  );

  // M_OFF == 4, S_OFF == 2 => M_OFF-1:S_OFF is [3:2] (live), S_OFF-1:M_OFF is [1:4] (dead)
  dead_branch_part #(.S_OFF(2), .M_OFF(4)) u_ex (
    .addr(addr), .y_if(ex_if), .y_uif(ex_uif),
    .y_case(ex_case), .y_fn(ex_fn), .y_tern(ex_tern)
  );

  initial begin
    addr = 8'h5a; // [3:0] = 4'ha, [3:2] = 2'b10
    #1;
    if (eq_if !== 4'ha || eq_uif !== 4'ha || eq_case !== 4'ha
        || eq_fn !== 4'ha || eq_tern !== 4'ha)
      $fatal(1, "u_eq mismatch: %h %h %h %h %h",
             eq_if, eq_uif, eq_case, eq_fn, eq_tern);
    if (ex_if !== 4'h2 || ex_uif !== 4'h2 || ex_case !== 4'h2
        || ex_fn !== 4'h2 || ex_tern !== 4'h2)
      $fatal(1, "u_ex mismatch: %h %h %h %h %h",
             ex_if, ex_uif, ex_case, ex_fn, ex_tern);
    $display("PASSED");
  end
endmodule
