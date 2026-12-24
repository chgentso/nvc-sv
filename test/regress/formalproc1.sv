module formalproc1(
  input bit clk,
  input bit rst_n,
  input bit en,
  input bit [1:0] sel,
  input bit a,
  input bit b,
  input bit c
);
  property p_lv;
    bit v;
    @(posedge clk) (en, v = a) |=> (b == v);
  endproperty

  // Inferred clock from a single event control with if/else-if/else and
  // case/casez path conditions
  always @(posedge clk) begin
    if (en) begin
      a_if: assert property (a |-> b);
    end else if (sel == 2'd0) begin
      a_elseif: assert property (b |-> a);
    end else begin
      a_else: assert property (disable iff (rst_n) (c |-> a));
    end

    case (sel)
      2'd0: a_case0: assert property (a |=> b);
      2'd1: a_case1: assert property (b |=> c);
      default: a_cased: assert property (c |=> a);
    endcase

    casez (sel)
      2'b0?: a_casez0: cover property (a ##1 b);
      2'b1?: a_casez1: assert property (a |-> c);
    endcase

    if (en) begin
      a_lv: assert property (p_lv);
    end
  end

  // Multi-event async reset sensitivity: A appears in the body so only
  // posedge clk qualifies for the inferred clock
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
    end else if (en) begin
      a_async: assert property (a |-> b);
    end
  end

  // Inferred clock with an iff condition
  always_ff @(posedge clk iff rst_n) begin
    a_iff: assert property (a |-> c);
  end
endmodule
