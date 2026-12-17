// A continuous assignment reads a variable of a child instance by a
// hierarchical name.  The parent body is shared by two instances whose
// children are different specialisations (the parameter only passes
// through the parent), so the name in the shared body is bound to the
// variable of one specialisation; the other must keep it too.
module vlog_hrefspec1_c #(parameter logic [7:0] SEED = 8'h1) (input clk, input rst_n);
  logic [3:0] cnt_q;
  logic [7:0] state_q;
  always_ff @(posedge clk or negedge rst_n)
    if (!rst_n) begin cnt_q <= '0; state_q <= SEED; end
    else begin cnt_q <= cnt_q + 1'b1; state_q <= {state_q[6:0], state_q[7]}; end
endmodule

module vlog_hrefspec1_m #(parameter logic [7:0] SEED = 8'h1)
  (input clk, input rst_n, output logic held, output logic [7:0] state);
  vlog_hrefspec1_c #(.SEED(SEED)) ci(clk, rst_n);
  assign held = (ci.cnt_q == 3);
  assign state = ci.state_q;
endmodule

module vlog_hrefspec1;
  logic clk = 0, rst_n = 1;
  logic h1, h2;
  logic [7:0] s1, s2;
  int errs = 0;
  vlog_hrefspec1_m #(.SEED(8'h5a)) a(clk, rst_n, h1, s1);
  vlog_hrefspec1_m #(.SEED(8'h81)) b(clk, rst_n, h2, s2);
  initial begin
    #1 rst_n = 0;
    #1 rst_n = 1;
    for (int i = 1; i <= 5; i++) begin
      #5 clk = 1;
      #5 clk = 0;
      if (h1 !== (i == 3) || h2 !== (i == 3)) begin
        errs++;
        $display("cycle %0d: h1=%b h2=%b", i, h1, h2);
      end
    end
    if (s1 !== 8'h4b || s2 !== 8'h30) begin
      errs++;
      $display("s1=%h s2=%h", s1, s2);
    end
    if (errs == 0) $display("PASSED");
  end
endmodule
