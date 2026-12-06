module const_branch_cell #(
   parameter     MODE = "MODE_B",
   parameter int P2   = 1,
   parameter int SEL  = 0
) (
   input  logic [7:0] a,
   input  logic [7:0] b,
   input  logic       en,
   output logic [7:0] q_if,
   output logic [7:0] q_case,
   output logic [7:0] q_str
);
   // Constant if/else with string + integer parameter comparison and short-circuit &&
   always @(*) begin
      if (MODE == "MODE_A" && P2 == 0) begin
         $display("UNREACHABLE MODE_A");
         $finish;
      end
      else if (MODE == "NONE" || P2 == 99) begin
         $display("UNREACHABLE CONST_OR");
         $finish;
      end
      else begin
         q_if = en ? (a + b) : (a & b);
      end
   end

   // Constant integer case selector with $display/$finish in dead default
   always @(a or b) begin
      case (SEL)
         0: q_case <= a;
         1: q_case <= b;
         default: begin
            $display("UNREACHABLE CASE SEL");
            $finish;
         end
      endcase
   end

   // Constant string-parameter case selector with $display/$finish in dead default
   always @(a or b) begin
      case (MODE)
         "MODE_A": q_str <= a ^ b;
         "MODE_B": q_str <= a - b;
         default: begin
            $display("UNREACHABLE STR CASE");
            $finish;
         end
      endcase
   end
endmodule

module svsim_const_branch1;
   logic [7:0] a, b;
   logic       en;
   logic [7:0] q_if0, q_case0, q_str0;
   logic [7:0] q_if1, q_case1, q_str1;

   const_branch_cell #(.MODE("MODE_B"), .P2(0), .SEL(0)) u0 (
      .a(a), .b(b), .en(en),
      .q_if(q_if0), .q_case(q_case0), .q_str(q_str0)
   );
   const_branch_cell #(.MODE("MODE_A"), .P2(1), .SEL(1)) u1 (
      .a(a), .b(b), .en(en),
      .q_if(q_if1), .q_case(q_case1), .q_str(q_str1)
   );

   initial begin
      a = 8'h15; b = 8'h03; en = 1'b1;
      #1 $display("t1: u0=(%02h,%02h,%02h) u1=(%02h,%02h,%02h)",
                  q_if0, q_case0, q_str0, q_if1, q_case1, q_str1);
      a = 8'h40; b = 8'h12; en = 1'b0;
      #1 $display("t2: u0=(%02h,%02h,%02h) u1=(%02h,%02h,%02h)",
                  q_if0, q_case0, q_str0, q_if1, q_case1, q_str1);
      a = 8'hff; b = 8'h01; en = 1'b1;
      #1 $display("t3: u0=(%02h,%02h,%02h) u1=(%02h,%02h,%02h)",
                  q_if0, q_case0, q_str0, q_if1, q_case1, q_str1);
      $finish;
   end
endmodule
