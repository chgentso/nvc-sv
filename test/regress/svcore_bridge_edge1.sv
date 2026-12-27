// Targeted edge-case regression for svcore/svsim direct arena bridges:
// 1. Clean 2-state at t=0 -> X -> Z -> 2-state transitions across bridge
// 2. Delayed @(posedge bridged_sig) and wait(bridged_sig == ...) (no deadlock)
// 3. Packed signal deposit/NBA teardown
// 4. Multi-driver wire rejection
// 5. SVA $past / $rose on bridged input (preponed snapshot ordering)
// 6. svsim -> svcore bridge path (continuous glue feeding svcore)
module br_edge_src(
  input  logic        clk,
  input  logic        rst_n,
  input  logic [1:0]  mode,   // 0=2s, 1=X, 2=Z
  input  logic [7:0]  din,
  output logic        pulse_out,
  output logic [7:0]  data_out,
  output logic [7:0]  sva_sig_out,
  output logic [15:0] wide_out
);
  logic        p_q;
  logic [7:0]  d_q;
  logic [7:0]  s_q;
  logic [15:0] w_q;

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      p_q <= 1'b0;
      d_q <= 8'h00;
      s_q <= 8'h00;
      w_q <= 16'h0000;
    end else begin
      p_q <= din[0];
      d_q <= din;
      s_q <= s_q + 8'h01;
      w_q <= {din, ~din};
    end
  end

  always_comb begin
    pulse_out   = (mode == 2'd1) ? 1'bx : ((mode == 2'd2) ? 1'bz : p_q);
    data_out    = (mode == 2'd1) ? 8'hxx : ((mode == 2'd2) ? 8'hzz : d_q);
    sva_sig_out = s_q;
    wide_out    = (mode == 2'd1) ? 16'hxxxx : ((mode == 2'd2) ? 16'hzzzz : w_q);
  end
endmodule

module br_edge_dst(
  input  logic        clk,
  input  logic        rst_n,
  input  logic        pulse_in,
  input  logic [7:0]  data_in,
  input  logic [7:0]  sva_sig_in,
  input  logic [7:0]  svsim_glue_in,
  input  logic [15:0] wide_in,
  output logic        pulse_q,
  output logic [7:0]  data_q,
  output logic [7:0]  sva_sig_q,
  output logic [7:0]  glue_q,
  output logic [15:0] wide_q
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) begin
      pulse_q   <= 1'b0;
      data_q    <= 8'h00;
      sva_sig_q <= 8'h00;
      glue_q    <= 8'h00;
      wide_q    <= 16'h0000;
    end else begin
      pulse_q   <= pulse_in;
      data_q    <= data_in;
      sva_sig_q <= sva_sig_in;
      glue_q    <= svsim_glue_in;
      wide_q    <= wide_in;
    end
  end

  // SVA sampling bridged input: preponed snapshot must precede eager bridge write
  int sva_rose_cnt = 0;
  int sva_past_ok  = 0;
  int sva_past_err = 0;
  always @(posedge clk) begin
    if (rst_n) begin
      if ($rose(pulse_in))
        sva_rose_cnt++;
      if (sva_sig_in > 8'd1) begin
        if ($past(sva_sig_in) == (sva_sig_in - 8'd1))
          sva_past_ok++;
        else
          sva_past_err++;
      end
    end
  end
endmodule

// Two separate writers to the same resolved wire (multi-driver rejection check)
module br_md_drv(
  input  logic clk,
  input  logic rst_n,
  input  logic en,
  input  logic val,
  output wire  out_w
);
  logic q;
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) q <= 1'b0;
    else if (en) q <= val;
  end
  assign out_w = en ? q : 1'bz;
endmodule

module br_md_obs(
  input  logic clk,
  input  logic rst_n,
  input  logic in_w,
  output logic obs_q
);
  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) obs_q <= 1'b0;
    else obs_q <= in_w;
  end
endmodule

// Combinational continuous-assign glue placed in svsim domain
module br_svsim_glue(
  input  logic [7:0] a,
  output logic [7:0] y
);
  wire [7:0] t1 = a ^ 8'h5a;
  assign y = {t1[6:0], t1[7]} + 8'h03;
endmodule

module svcore_bridge_edge1;
  logic        clk = 0;
  logic        rst_n = 0;
  logic [1:0]  mode = 2'd0;
  logic [7:0]  din = 8'h00;

  logic        pulse_w;
  logic [7:0]  data_w;
  logic [7:0]  sva_sig_w;
  logic [15:0] wide_w;
  logic [7:0]  glue_w;

  logic        pulse_q;
  logic [7:0]  data_q;
  logic [7:0]  sva_sig_q;
  logic [7:0]  glue_q;
  logic [15:0] wide_q;

  // Multi-driver net
  wire  md_bus;
  logic md_en0 = 0, md_en1 = 0;
  logic md_v0 = 0, md_v1 = 0;
  logic md_obs_q;

  // Packed vector exercised by NBA deposit teardown after bridges activate
  logic [15:0] packed_bus;
  logic [15:0] packed_q;

  br_edge_src u_src(
    .clk(clk), .rst_n(rst_n), .mode(mode), .din(din),
    .pulse_out(pulse_w), .data_out(data_w),
    .sva_sig_out(sva_sig_w), .wide_out(wide_w)
  );

  br_svsim_glue u_glue(
    .a(data_w), .y(glue_w)
  );

  br_edge_dst u_dst(
    .clk(clk), .rst_n(rst_n),
    .pulse_in(pulse_w), .data_in(data_w),
    .sva_sig_in(sva_sig_w), .svsim_glue_in(glue_w),
    .wide_in(wide_w),
    .pulse_q(pulse_q), .data_q(data_q),
    .sva_sig_q(sva_sig_q), .glue_q(glue_q),
    .wide_q(wide_q)
  );

  br_md_drv u_md0(.clk(clk), .rst_n(rst_n), .en(md_en0), .val(md_v0), .out_w(md_bus));
  br_md_drv u_md1(.clk(clk), .rst_n(rst_n), .en(md_en1), .val(md_v1), .out_w(md_bus));
  br_md_obs u_mdo(.clk(clk), .rst_n(rst_n), .in_w(md_bus), .obs_q(md_obs_q));

  always_ff @(posedge clk or negedge rst_n) begin
    if (!rst_n) packed_q <= 16'h0000;
    else packed_q <= packed_bus;
  end

  // Delayed waiter on bridged signals (must NOT deadlock!)
  int woke_posedge = 0;
  int woke_wait = 0;
  initial begin
    #50;
    @(posedge pulse_w);
    woke_posedge = 1;
    $display("WOKE_POSEDGE t=%0t p=%b", $time, pulse_w);
  end
  initial begin
    #50;
    wait (data_w == 8'h3c);
    woke_wait = 1;
    $display("WOKE_WAIT t=%0t d=%h", $time, data_w);
  end

  task automatic tick(input int cyc);
    #5 clk = 1'b1;
    #5 clk = 1'b0;
    $display("T%02d p=%b d=%h w=%h s=%h g=%h md=%b pk=%h",
             cyc, pulse_q, data_q, wide_q, sva_sig_q, glue_q, md_obs_q, packed_q);
  endtask

  initial begin
    rst_n = 0; mode = 2'd0; din = 8'h00; packed_bus = 16'h0000;
    tick(0);
    rst_n = 1;
    // Clean 2-state cycles first
    din = 8'h10; tick(1);
    din = 8'h11; tick(2);
    din = 8'h12; tick(3);
    din = 8'h13; tick(4);
    // At t=50 delayed waiters arm; toggle pulse_w 0->1 and hit data_w==8'h3c
    din = 8'h22; tick(5);
    din = 8'h3c; tick(6);
    din = 8'h3d; tick(7);

    // 2s -> X -> Z -> 2s transitions across bridge (must preserve X/Z exactly!)
    mode = 2'd1; tick(8);
    $display("XZ1 p=%b d=%b w=%b", pulse_w, data_w, wide_w);
    mode = 2'd2; tick(9);
    $display("XZ2 p=%b d=%b w=%b", pulse_w, data_w, wide_w);
    mode = 2'd0; din = 8'h7b; tick(10);

    // Exercise multi-driver wire (both writers drive md_bus; non-conflicting values)
    md_en0 = 1; md_v0 = 1; md_en1 = 0; tick(11);
    md_en0 = 0; md_en1 = 1; md_v1 = 1; tick(12);
    md_en0 = 1; md_en1 = 1; md_v0 = 1; md_v1 = 1; tick(13);

    // Packed NBA deposit
    packed_bus <= 16'ha55a;
    tick(14);
    packed_bus <= 16'h3c9e;
    tick(15);

    $display("DONE rose=%0d past_ok=%0d past_err=%0d wp=%0d ww=%0d",
             u_dst.sva_rose_cnt, u_dst.sva_past_ok, u_dst.sva_past_err,
             woke_posedge, woke_wait);
    $finish;
  end
endmodule
