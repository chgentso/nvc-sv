// Per-instance upward subroutine lookup across multiple parents, nested
// hierarchy levels, and generate blocks (IEEE 1800-2017 23.8)
module leaf(output reg [7:0] q, output reg [7:0] f);
  initial begin
    #1 put(q);
    f = get(8'd10);
  end
endmodule

module mid(output wire [7:0] q, output wire [7:0] f);
  // Instance name 'u' matches parent instance name to verify full-path binding
  leaf u(q, f);
endmodule

module pa(output wire [7:0] q1, output wire [7:0] f1,
          output wire [7:0] q2, output wire [7:0] f2);
  task put(output [7:0] o);
    o = 8'd1;
  endtask
  function [7:0] get(input [7:0] x);
    get = x + 8'd1;
  endfunction
  leaf l(q1, f1);
  mid u(q2, f2);
endmodule

module pb(output wire [7:0] q1, output wire [7:0] f1,
          output wire [7:0] q2, output wire [7:0] f2);
  task put(output [7:0] o);
    o = 8'd2;
  endtask
  function [7:0] get(input [7:0] x);
    get = x + 8'd2;
  endfunction
  leaf l(q1, f1);
  mid u(q2, f2);
endmodule

module pc(output wire [7:0] q, output wire [7:0] f);
  task put(output [7:0] o);
    o = 8'd3;
  endtask
  function [7:0] get(input [7:0] x);
    get = x + 8'd3;
  endfunction
  leaf l(q, f);
endmodule

module vlog_upcall3;
  wire [7:0] qa1, fa1, qa2, fa2;
  wire [7:0] qb1, fb1, qb2, fb2;
  wire [7:0] qc, fc;
  wire [7:0] gq0, gf0, gq1, gf1;
  wire [7:0] gm_q0, gm_f0, gm_q1, gm_f1;

  pa u(qa1, fa1, qa2, fa2);
  pb ib(qb1, fb1, qb2, fb2);
  pc ic(qc, fc);

  genvar i;
  generate
    for (i = 0; i < 2; i = i + 1) begin : g
      wire [7:0] lq, lf, mq, mf;
      task put(output [7:0] o);
        o = 8'd20 + i;
      endtask
      function [7:0] get(input [7:0] x);
        get = x + 8'd20 + i;
      endfunction
      leaf l(lq, lf);
      mid m(mq, mf);
    end
  endgenerate

  assign gq0 = g[0].lq; assign gf0 = g[0].lf;
  assign gq1 = g[1].lq; assign gf1 = g[1].lf;
  assign gm_q0 = g[0].mq; assign gm_f0 = g[0].mf;
  assign gm_q1 = g[1].mq; assign gm_f1 = g[1].mf;

  initial begin
    #2;
    $display("a=%0d,%0d,%0d,%0d b=%0d,%0d,%0d,%0d c=%0d,%0d",
             qa1, fa1, qa2, fa2, qb1, fb1, qb2, fb2, qc, fc);
    $display("g=%0d,%0d,%0d,%0d gm=%0d,%0d,%0d,%0d",
             gq0, gf0, gq1, gf1, gm_q0, gm_f0, gm_q1, gm_f1);
    if (qa1 === 8'd1 && fa1 === 8'd11 && qa2 === 8'd1 && fa2 === 8'd11 &&
        qb1 === 8'd2 && fb1 === 8'd12 && qb2 === 8'd2 && fb2 === 8'd12 &&
        qc === 8'd3 && fc === 8'd13 &&
        gq0 === 8'd20 && gf0 === 8'd30 && gq1 === 8'd21 && gf1 === 8'd31 &&
        gm_q0 === 8'd20 && gm_f0 === 8'd30 && gm_q1 === 8'd21 && gm_f1 === 8'd31)
      $display("PASSED");
    else
      $display("FAILED");
  end
endmodule
