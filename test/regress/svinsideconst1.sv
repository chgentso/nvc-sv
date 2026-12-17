// IEEE 1800-2017 11.2.1 and 11.4.13: inside is a constant expression
// operator, usable in generate conditions, localparams and ranges
package svinsideconst1_pkg;
  typedef enum logic [2:0] { RW, RO, WO, W1C } acc_e;
  localparam int ARR [3] = '{4, 8, 12};
endpackage

module svinsideconst1_sub import svinsideconst1_pkg::*; #(parameter acc_e Acc = RW, parameter int A = 1) (output logic w, output int nb);
  localparam bit InR = A inside {[3:5], 9};
  logic [(A inside {1, 2}) ? 7 : 3 : 0] vec;
  if (Acc inside {RW, WO}) begin : g_w
    assign w = 1'b1;
  end else begin : g_nw
    assign w = 1'b0;
  end
  assign nb = $bits(vec) + (InR ? 100 : 0);
endmodule

module svinsideconst1;
  import svinsideconst1_pkg::*;
  localparam logic L1 = 4'b1x10 inside {4'b1010};
  localparam logic L2 = 4'b1x10 inside {4'b1010, 4'b0000};
  localparam logic L3 = 4'b1010 inside {4'b1x1z};
  localparam logic L4 = 4'b1010 inside {4'b0x1z};
  localparam logic L5 = 4'b1x10 inside {4'b1010, 4'b1x10};
  localparam logic L6 = 5 inside {[1:3]};
  localparam logic L7 = 5 inside {[1:3], [5:$]};
  localparam logic L8 = 8 inside {ARR};
  localparam logic L9 = -1 inside {[-3:-1]};
  localparam logic L10 = 2'bz1 inside {2'b11};
  logic w1, w2, w3;
  int n1, n2, n3;
  svinsideconst1_sub #(.Acc(RW), .A(1)) u1 (w1, n1);
  svinsideconst1_sub #(.Acc(RO), .A(4)) u2 (w2, n2);
  svinsideconst1_sub #(.Acc(WO), .A(9)) u3 (w3, n3);
  initial begin
    #1;
    $display("%b %b %b %b %b %b %b %b %b %b", L1, L2, L3, L4, L5, L6, L7, L8, L9, L10);
    $display("%b %b %b %0d %0d %0d", w1, w2, w3, n1, n2, n3);
  end
endmodule
