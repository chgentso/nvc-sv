`timescale 1ns/1ns

module svcore_prehash_mem1_sub (
  input  logic       clk,
  input  logic       we,
  input  logic [2:0] waddr,
  input  logic [7:0] wdata,
  input  logic [2:0] raddr,
  output logic [7:0] q
);
  // Extra dead/aliased nets so mem_id exceeds compacted r->verts.count
  wire n00, n01, n02, n03, n04, n05, n06, n07;
  wire n08, n09, n10, n11, n12, n13, n14, n15;
  wire n16, n17, n18, n19, n20, n21, n22, n23;
  wire n24, n25, n26, n27, n28, n29, n30, n31;
  wire n32, n33, n34, n35, n36, n37, n38, n39;
  wire n40, n41, n42, n43, n44, n45, n46, n47;
  wire n48, n49, n50, n51, n52, n53, n54, n55;
  wire n56, n57, n58, n59, n60, n61, n62, n63;

  assign n00 = raddr[0];
  assign n01 = n00; assign n02 = n01; assign n03 = n02; assign n04 = n03;
  assign n05 = n04; assign n06 = n05; assign n07 = n06; assign n08 = n07;
  assign n09 = n08; assign n10 = n09; assign n11 = n10; assign n12 = n11;
  assign n13 = n12; assign n14 = n13; assign n15 = n14; assign n16 = n15;
  assign n17 = n16; assign n18 = n17; assign n19 = n18; assign n20 = n19;
  assign n21 = n20; assign n22 = n21; assign n23 = n22; assign n24 = n23;
  assign n25 = n24; assign n26 = n25; assign n27 = n26; assign n28 = n27;
  assign n29 = n28; assign n30 = n29; assign n31 = n30; assign n32 = n31;
  assign n33 = n32; assign n34 = n33; assign n35 = n34; assign n36 = n35;
  assign n37 = n36; assign n38 = n37; assign n39 = n38; assign n40 = n39;
  assign n41 = n40; assign n42 = n41; assign n43 = n42; assign n44 = n43;
  assign n45 = n44; assign n46 = n45; assign n47 = n46; assign n48 = n47;
  assign n49 = n48; assign n50 = n49; assign n51 = n50; assign n52 = n51;
  assign n53 = n52; assign n54 = n53; assign n55 = n54; assign n56 = n55;
  assign n57 = n56; assign n58 = n57; assign n59 = n58; assign n60 = n59;
  assign n61 = n60; assign n62 = n61; assign n63 = n62;

  logic [7:0] mem [0:7];

  always @(posedge clk) begin
    if (we)
      mem[waddr] <= wdata;
    q <= mem[raddr];
  end
endmodule

module svcore_prehash_mem1;
  logic       clk = 0;
  logic       we = 0;
  logic [2:0] waddr = 0;
  logic [7:0] wdata = 0;
  logic [2:0] raddr = 0;
  logic [7:0] q0, q1;

  svcore_prehash_mem1_sub u0 (
    .clk(clk), .we(we), .waddr(waddr), .wdata(wdata), .raddr(raddr), .q(q0)
  );
  svcore_prehash_mem1_sub u1 (
    .clk(clk), .we(we), .waddr(waddr), .wdata(wdata), .raddr(raddr), .q(q1)
  );

  initial begin
    we = 1; waddr = 3'd2; wdata = 8'ha5;
    #5 clk = 1; #5 clk = 0;
    we = 0; raddr = 3'd2;
    #5 clk = 1; #5 clk = 0;
    if (q0 !== 8'ha5 || q1 !== 8'ha5)
      $fatal(1, "FAIL q0=%h q1=%h", q0, q1);
    $display("PASSED");
  end
endmodule
