// Verilog FSM state coverage: enum, localparam binary, localparam one-hot,
// multiple instances, and X/Z state safety.
module fsm_enum_m (
  input  logic clk,
  input  logic rst,
  input  logic go,
  input  logic skip_err
);
  typedef enum logic [1:0] {
    E_IDLE = 2'd0,
    E_RUN  = 2'd1,
    E_DONE = 2'd2,
    E_ERR  = 2'd3
  } estate_t;

  estate_t state, next;

  always_ff @(posedge clk) begin
    if (rst)
      state <= E_IDLE;
    else
      state <= next;
  end

  always_comb begin
    next = state;
    case (state)
      E_IDLE: if (go) next = E_RUN;
      E_RUN:  if (!skip_err) next = E_ERR; else next = E_DONE;
      E_DONE: next = E_IDLE;
      E_ERR:  next = E_IDLE;
      default: next = E_IDLE;
    endcase
  end
endmodule

module fsm_bin_m (
  input logic clk,
  input logic rst,
  input logic go
);
  localparam [1:0] B_IDLE = 2'd0;
  localparam [1:0] B_WAIT = 2'd1;
  localparam [1:0] B_WORK = 2'd2;
  localparam [1:0] B_DEAD = 2'd3;

  logic [1:0] state, next;

  always_ff @(posedge clk) begin
    if (rst)
      state <= B_IDLE;
    else
      state <= next;
  end

  always_comb begin
    next = state;
    case (state)
      B_IDLE: if (go) next = B_WAIT;
      B_WAIT: next = B_WORK;
      B_WORK: next = B_IDLE;
      B_DEAD: next = B_IDLE;
      default: next = B_IDLE;
    endcase
  end
endmodule

module fsm_onehot_m (
  input logic clk,
  input logic rst,
  input logic go
);
  localparam [3:0] O_IDLE = 4'b0001;
  localparam [3:0] O_STEP = 4'b0010;
  localparam [3:0] O_STOP = 4'b0100;
  localparam [3:0] O_UNUSED = 4'b1000;

  logic [3:0] state, next;

  always_ff @(posedge clk) begin
    if (rst)
      state <= O_IDLE;
    else
      state <= next;
  end

  always_comb begin
    next = state;
    case (state)
      O_IDLE: if (go) next = O_STEP;
      O_STEP: next = O_STOP;
      O_STOP: next = O_IDLE;
      O_UNUSED: next = O_IDLE;
      default: next = O_IDLE;
    endcase
  end
endmodule

module vlog_cover_fsm;
  logic clk = 0, rst = 1, go = 0;

  fsm_enum_m u_enum_a (.clk(clk), .rst(rst), .go(go), .skip_err(1'b1));
  fsm_enum_m u_enum_b (.clk(clk), .rst(rst), .go(go), .skip_err(1'b0));
  fsm_bin_m  u_bin    (.clk(clk), .rst(rst), .go(go));
  fsm_onehot_m u_oh   (.clk(clk), .rst(rst), .go(go));

  task automatic tick;
    #5 clk = 1;
    #5 clk = 0;
  endtask

  initial begin
    // Drive X/Z briefly while in reset to verify no crash or bogus bin hit
    rst = 1'bx;
    tick();
    rst = 1'b1;
    tick();
    rst = 1'b0;
    go = 1'b1;
    tick(); // -> E_RUN / B_WAIT / O_STEP
    go = 1'b0;
    tick(); // -> E_DONE (a), E_ERR (b) / B_WORK / O_STOP
    tick(); // -> E_IDLE / B_IDLE / O_IDLE
    $display("PASSED");
    $finish;
  end
endmodule
