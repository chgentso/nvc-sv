// Combinational processes of two module bodies that wake each other
// through a valid/ready handshake: each stores a default value first and
// then the value of a branch, so each run sets the signal the other reads
// to 0 and back to 1.  Under --sv-engine=fast both are cones, connected
// inside the body of their parent (the cycle is not inside one body), and
// settle as in the kernel instead of reaching the delta cycle limit.  Compared with --rtl-islands=off per time step.

module wake2_src(input logic clk, input logic rst, input logic en,
                 input logic rdy, output logic valid, output logic take,
                 output logic [3:0] cnt);
  always_comb begin
    valid = 1'b0;
    take = 1'b0;
    if (en) begin
      valid = 1'b1;
      if (rdy)
        take = 1'b1;
    end
  end

  always_ff @(posedge clk)
    if (rst) cnt <= '0;
    else if (take) cnt <= cnt + 4'd1;
endmodule

module wake2_snk(input logic clk, input logic rst, input logic valid,
                 output logic rdy, output logic [3:0] got);
  logic room;

  always_comb begin
    rdy = 1'b0;
    if (valid)
      rdy = room;
  end

  always_ff @(posedge clk)
    if (rst) got <= '0;
    else if (valid && rdy) got <= got + 4'd1;

  assign room = got != 4'd9;
endmodule

module wake2_top(input logic clk, input logic rst, input logic en,
                 output logic valid, output logic rdy, output logic take,
                 output logic [3:0] cnt, output logic [3:0] got);
  wake2_src src(.clk, .rst, .en, .rdy, .valid, .take, .cnt);
  wake2_snk snk(.clk, .rst, .valid, .rdy, .got);
endmodule

module svsim_wake2;
  logic clk = 0, rst = 1, en = 0;
  wire valid, rdy, take;
  wire [3:0] cnt, got;

  wake2_top u(.clk, .rst, .en, .valid, .rdy, .take, .cnt, .got);

  always #5 clk = !clk;

  initial begin
    @(negedge clk) rst = 0;
    repeat (14) begin
      @(negedge clk);
      $display("%0t valid=%b rdy=%b take=%b cnt=%0d got=%0d", $time, valid,
               rdy, take, cnt, got);
      en = !en || cnt > 3;
    end
    $finish;
  end
endmodule
