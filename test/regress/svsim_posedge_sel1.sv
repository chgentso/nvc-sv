`timescale 1ns/1ps

typedef struct packed {
  logic [2:0] pad_hi;
  logic       clk;
  logic       rst_n;
  logic [1:0] pad_lo;
} clk_bundle_t;

module dut (
  input  logic [7:0]  v_desc,
  input  logic [0:7]  v_asc,
  input  logic [70:0] v_wide,
  input  logic [3:0]  rst_v,
  input  clk_bundle_t bundle,
  input  logic [7:0]  d,
  output logic [3:0]  q_gen,
  output logic [7:0]  q_same_vec,
  output logic [7:0]  q_diff_vec,
  output logic [7:0]  q_asc_pos,
  output logic [7:0]  q_asc_neg,
  output logic [7:0]  q_wide,
  output logic [7:0]  q_part,
  output logic [7:0]  q_struct,
  output logic [7:0]  q_neg
);
  // 1. Generate-loop constant bit-selects on descending vector (like C906 APB matrix)
  genvar g;
  generate
    for (g = 0; g < 4; g = g + 1) begin : GEN_BIT
      always @(posedge v_desc[g] or negedge rst_v[0]) begin
        if (!rst_v[0])
          q_gen[g] <= 1'b0;
        else
          q_gen[g] <= d[g];
      end
    end
  endgenerate

  // 2. Async reset on a DIFFERENT bit of the SAME vector
  always @(posedge v_desc[0] or negedge v_desc[3]) begin
    if (!v_desc[3])
      q_same_vec <= 8'hA5;
    else
      q_same_vec <= d;
  end

  // 3. Async reset on a bit of a different vector
  always @(posedge v_desc[2] or negedge rst_v[1]) begin
    if (!rst_v[1])
      q_diff_vec <= 8'h5A;
    else
      q_diff_vec <= d ^ 8'hFF;
  end

  // 4. Negedge on a descending vector bit
  always @(negedge v_desc[6]) begin
    q_neg <= d;
  end

  // 5. Ascending vector [0:7]: v_asc[0] is MSB, v_asc[7] is LSB, v_asc[2] is middle
  always @(posedge v_asc[2] or negedge v_asc[7]) begin
    if (!v_asc[7])
      q_asc_pos <= 8'h3C;
    else
      q_asc_pos <= d;
  end

  always @(negedge v_asc[0]) begin
    q_asc_neg <= d;
  end

  // 6. Wide vector (> 64 bits): bit 66 lives in word 1
  always @(posedge v_wide[66] or negedge v_wide[70]) begin
    if (!v_wide[70])
      q_wide <= 8'h99;
    else
      q_wide <= d;
  end

  // 7. Constant 1-bit part-selects
  always @(posedge v_desc[5:5] or negedge rst_v[2+:1]) begin
    if (!rst_v[2])
      q_part <= 8'h11;
    else
      q_part <= d;
  end

  // 8. Packed struct 1-bit members
  always @(posedge bundle.clk or negedge bundle.rst_n) begin
    if (!bundle.rst_n)
      q_struct <= 8'h77;
    else
      q_struct <= d;
  end
endmodule

module top;
  logic [7:0]  v_desc = 8'b0000_1000;
  logic [0:7]  v_asc  = 8'b0000_0001;
  logic [70:0] v_wide = {1'b1, 70'd0};
  logic [3:0]  rst_v  = 4'b1111;
  clk_bundle_t bundle = 7'b000_0_1_00;
  logic [7:0]  d      = 8'h00;

  wire [3:0] q_gen;
  wire [7:0] q_same_vec, q_diff_vec, q_asc_pos, q_asc_neg, q_wide, q_part, q_struct, q_neg;

  dut u_dut (.*);

  task show(input integer step);
    begin
      #2;
      $display("S%02d gen=%b same=%h diff=%h ascp=%h ascn=%h wide=%h part=%h st=%h neg=%h",
               step, q_gen, q_same_vec, q_diff_vec, q_asc_pos, q_asc_neg,
               q_wide, q_part, q_struct, q_neg);
    end
  endtask

  initial begin
    // Initial async resets
    #5;
    rst_v = 4'b0000;
    v_desc[3] = 1'b0;
    v_asc[7] = 1'b0;
    v_wide[70] = 1'b0;
    bundle.rst_n = 1'b0;
    show(1);

    // Release resets
    #5;
    rst_v = 4'b1111;
    v_desc[3] = 1'b1;
    v_asc[7] = 1'b1;
    v_wide[70] = 1'b1;
    bundle.rst_n = 1'b1;
    show(2);

    // Toggle UNRELATED bits only: nothing should clock!
    #5 d = 8'h12;
    v_desc[7] = 1'b1; v_desc[4] = 1'b1;
    v_asc[1] = 1'b1; v_asc[3] = 1'b1; v_asc[5] = 1'b1;
    v_wide[0] = 1'b1; v_wide[65] = 1'b1; v_wide[67] = 1'b1;
    bundle.pad_hi = 3'b101; bundle.pad_lo = 2'b11;
    show(3);

    // Toggle unrelated bits back to 0: still nothing should clock!
    #5 d = 8'h34;
    v_desc[7] = 1'b0; v_desc[4] = 1'b0;
    v_asc[1] = 1'b0; v_asc[3] = 1'b0; v_asc[5] = 1'b0;
    v_wide[0] = 1'b0; v_wide[65] = 1'b0; v_wide[67] = 1'b0;
    bundle.pad_hi = 3'b000; bundle.pad_lo = 2'b00;
    show(4);

    // Clock v_desc[0]: updates q_gen[0] and q_same_vec only
    #5 d = 8'h55; v_desc[0] = 1'b1;
    show(5);
    #5 v_desc[0] = 1'b0;
    show(6);

    // Clock v_desc[2]: updates q_gen[2] and q_diff_vec only
    #5 d = 8'h6E; v_desc[2] = 1'b1;
    show(7);

    // Negedge v_desc[6]: 0->1 must NOT fire, 1->0 MUST fire
    #5 d = 8'h77; v_desc[6] = 1'b1;
    show(8);
    #5 d = 8'h88; v_desc[6] = 1'b0;
    show(9);

    // Ascending vector: posedge v_asc[2], negedge v_asc[0]
    #5 d = 8'h9A; v_asc[2] = 1'b1; v_asc[0] = 1'b1;
    show(10);
    #5 d = 8'hBC; v_asc[0] = 1'b0;
    show(11);

    // Wide vector >64-bit: posedge v_wide[66]
    #5 d = 8'hDE; v_wide[66] = 1'b1;
    show(12);
    #5 v_wide[66] = 1'b0;
    show(13);

    // Part-select & packed struct
    #5 d = 8'hF1; v_desc[5] = 1'b1; bundle.clk = 1'b1;
    show(14);
    #5 v_desc[5] = 1'b0; bundle.clk = 1'b0;
    show(15);

    // Async reset via same vector bit v_desc[3] (1->0)
    #5 v_desc[3] = 1'b0;
    show(16);
    #5 v_desc[3] = 1'b1;

    // 4-state X/Z transitions on v_desc[1] (posedge) and v_desc[6] (negedge)
`ifndef TWO_STATE
    #5 d = 8'h0F; v_desc[1] = 1'bx; // 0->x IS posedge
    show(17);
    #5 d = 8'h00; v_desc[1] = 1'bz; // x->z is NOT posedge
    show(18);
    #5 d = 8'h02; v_desc[1] = 1'b1; // z->1 IS posedge
    show(19);
    #5 d = 8'hAB; v_desc[6] = 1'b1;
    #5 d = 8'hCD; v_desc[6] = 1'bz; // 1->z IS negedge
    show(20);
    #5 d = 8'hEF; v_desc[6] = 1'bx; // z->x is NOT negedge
    show(21);
    #5 d = 8'h42; v_desc[6] = 1'b0; // x->0 IS negedge
    show(22);
`endif

    $finish;
  end
endmodule
