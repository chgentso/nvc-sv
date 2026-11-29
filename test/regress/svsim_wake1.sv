// Combinational processes that wake each other through nets they all
// write and read (an element each of the same arrays, a default value
// first, then the value of a branch) settle under --sv-engine=fast as they
// do in the kernel, which waits on the elements a process reads: they
// stay in the kernel.  Compared with --rtl-islands=off per time step.

module wake1_dut(input logic clk, input logic rst, input logic [1:0] go,
                 output logic [1:0] st [1:0]);
  logic [1:0] nxt [1:0];
  logic       en  [1:0];

  always_comb begin
    nxt[0] = 2'd0;
    en[0] = 1'b0;
    case (st[0])
      2'd0: begin nxt[0] = 2'd1; en[0] = go[0]; end
      2'd1: begin nxt[0] = 2'd2; en[0] = !en[1]; end
      default: begin nxt[0] = 2'd0; en[0] = en[0] | go[0]; end
    endcase
  end

  always_comb begin
    nxt[1] = 2'd0;
    en[1] = 1'b0;
    case (st[1])
      2'd0: begin nxt[1] = 2'd1; en[1] = go[1]; end
      2'd1: begin nxt[1] = 2'd2; en[1] = 1'b1; end
      default: begin nxt[1] = 2'd0; en[1] = en[1] | go[1]; end
    endcase
  end

  always_ff @(posedge clk)
    if (rst) st[0] <= 2'd0;
    else if (en[0]) st[0] <= nxt[0];

  always_ff @(posedge clk)
    if (rst) st[1] <= 2'd0;
    else if (en[1]) st[1] <= nxt[1];
endmodule

module svsim_wake1;
  logic clk = 0, rst = 1;
  logic [1:0] go = 0;
  wire [1:0] st [1:0];

  wake1_dut u(.clk, .rst, .go, .st);

  always #5 clk = !clk;

  initial begin
    @(negedge clk) rst = 0;
    repeat (10) begin
      @(negedge clk);
      $display("%0t st=%0d %0d", $time, st[0], st[1]);
      go = go + 2'd1;
    end
    $finish;
  end
endmodule
