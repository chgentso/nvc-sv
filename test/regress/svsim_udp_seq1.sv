`timescale 1ns/1ps

// Edge-triggered DFF with async active-low clear/preset, clock enable,
// notifier toggle, p/n/b/?/(0x)/(1x)/- symbols, and no-match -> x
primitive seq_dff_ar (q, clr_n, pre_n, en, d, ck, notif);
  output q;
  reg q;
  input clr_n, pre_n, en, d, ck, notif;
  table
    // clr_n pre_n en d ck notif : q : q_next
       0     1     ?  ? ?  ?     : ? : 0;   // async clear
       1     0     ?  ? ?  ?     : ? : 1;   // async preset
       1     1     1  0 r  ?     : ? : 0;   // rising clock, d=0
       1     1     1  1 r  ?     : ? : 1;   // rising clock, d=1
       1     1     0  ? p  ?     : ? : -;   // disabled clock
       1     1     1  0 (0x) ?   : 0 : 0;   // clock 0->x holding 0
       1     1     1  1 (0x) ?   : 1 : 1;   // clock 0->x holding 1
       1     1     1  0 (1x) ?   : 0 : 0;   // clock 1->x holding 0
       1     1     1  1 (1x) ?   : 1 : 1;   // clock 1->x holding 1
       1     1     ?  ? n  ?     : ? : -;   // falling/negative clock
       1     1     ?  * ?  ?     : b : -;   // data change while q is 0/1
       1     1     *  ? ?  ?     : b : -;   // enable change while q is 0/1
       (?1)  1     ?  ? ?  ?     : ? : -;   // release clear
       1     (?1)  ?  ? ?  ?     : ? : -;   // release preset
       1     1     ?  ? ?  *     : ? : x;   // notifier toggle -> x
  endtable
endprimitive

// DFF with initial 0
primitive seq_dff_init0 (q, d, ck);
  output q;
  reg q;
  input d, ck;
  initial q = 1'b0;
  table
    0 (01) : ? : 0;
    1 (01) : ? : 1;
    ? (?0) : ? : -;
    * ?    : ? : -;
  endtable
endprimitive

// DFF with initial 1
primitive seq_dff_init1 (q, d, ck);
  output q;
  reg q;
  input d, ck;
  initial q = 1'b1;
  table
    0 (01) : ? : 0;
    1 (01) : ? : 1;
    ? (?0) : ? : -;
    * ?    : ? : -;
  endtable
endprimitive

// Level-sensitive transparent latch
primitive seq_latch (q, en, d);
  output q;
  reg q;
  input en, d;
  table
    1 0 : ? : 0;
    1 1 : ? : 1;
    0 ? : ? : -;
    x 0 : 0 : 0;
    x 1 : 1 : 1;
  endtable
endprimitive

// Combinational inverter UDP for toggle feedback loop
primitive seq_inv (y, a);
  output y;
  input a;
  table
    0 : 1;
    1 : 0;
    x : x;
  endtable
endprimitive

// Simple DFF with async clear for shift register and feedback loop
primitive seq_dff_c (q, clr_n, d, ck);
  output q;
  reg q;
  input clr_n, d, ck;
  table
    0 ? ?    : ? : 0;
    1 0 (01) : ? : 0;
    1 1 (01) : ? : 1;
    1 ? (?0) : ? : -;
    1 * ?    : ? : -;
    (?1) ? ? : ? : -;
  endtable
endprimitive

module svsim_udp_seq1;
  // 1. DFF with async clear/preset, enable, notifier
  reg clr_n = 0, pre_n = 1, en = 1, d = 0, ck = 0, notif = 0;
  wire q_ar;
  seq_dff_ar u_ar (q_ar, clr_n, pre_n, en, d, ck, notif);

  // 2. Initial 0 and initial 1 with time-0 event observers
  reg d_i = 1, ck_i = 0;
  wire q_i0, q_i1;
  reg obs0 = 1'bx, obs1 = 1'bx;
  integer ev0 = 0, ev1 = 0;
  seq_dff_init0 u_i0 (q_i0, d_i, ck_i);
  seq_dff_init1 u_i1 (q_i1, ~d_i, ck_i);
  always @(q_i0) begin obs0 <= q_i0; ev0 = ev0 + 1; end
  always @(q_i1) begin obs1 <= q_i1; ev1 = ev1 + 1; end

  // 3. Level-sensitive latch
  reg len = 0, ld = 0;
  wire q_l;
  seq_latch u_l (q_l, len, ld);

  // 4. Feedback toggle loop
  reg t_clr = 0, t_ck = 0;
  wire t_q, t_dn;
  seq_inv u_inv (t_dn, t_q);
  seq_dff_c u_tff (t_q, t_clr, t_dn, t_ck);

  // 5. 4-stage shift register (zero shoot-through check)
  reg s_clr = 0, s_in = 0, s_ck = 0;
  wire s0, s1, s2, s3;
  seq_dff_c u_s0 (s0, s_clr, s_in, s_ck);
  seq_dff_c u_s1 (s1, s_clr, s0,   s_ck);
  seq_dff_c u_s2 (s2, s_clr, s1,   s_ck);
  seq_dff_c u_s3 (s3, s_clr, s2,   s_ck);

  // 6. Active-region update before #0/NBA (contrast with regular NBA FF)
  reg a_clr = 0, a_d = 0, a_ck = 0;
  wire a_q, a_qn, a_lq;
  reg a_nba = 0;
  seq_dff_c u_adff (a_q, a_clr, a_d, a_ck);
  seq_inv   u_ainv (a_qn, a_q);
  seq_latch u_alat (a_lq, 1'b1, a_qn);
  always @(posedge a_ck or negedge a_clr) begin
    if (!a_clr) a_nba <= 1'b0;
    else        a_nba <= a_d;
  end
  always @(posedge a_ck) begin
    #0;
    $display("act_#0: d=%b udp=%b lat=%b nba=%b", a_d, a_q, a_lq, a_nba);
  end

  // 7. x-initialized sequential UDP (no initial, no level match at t=0):
  //    must NOT emit a time-0 event or wake downstream always @(...)
  reg x_clr = 1'b1, x_d, x_ck, x_sel;
  wire q_x0;
  reg lut_x0;
  integer ev_x0 = 0, ev_lut = 0;
  seq_dff_c u_x0 (q_x0, x_clr, x_d, x_ck);
  always @(q_x0) ev_x0 = ev_x0 + 1;
  always @(q_x0 or x_sel) begin
    lut_x0 = (q_x0 === 1'b0) ? 1'b1 : 1'b0;
    ev_lut = ev_lut + 1;
  end

  // 8. z <-> x input transitions on sequential UDPs (without vs with initial)
  reg zx_clr = 1'b0, zx_d = 1'b0, zx_ck = 1'b0;
  wire q_zx, q_zxi;
  seq_dff_c     u_zx  (q_zx,  zx_clr, zx_d, zx_ck);
  seq_dff_init0 u_zxi (q_zxi, zx_d,   zx_ck);

  integer i;

  initial begin
    #1;
    $display("t0: q_ar=%b i0=%b/%b(%0d) i1=%b/%b(%0d) l=%b t=%b sr=%b%b%b%b x0=%b(%0d/%0d)",
             q_ar, q_i0, obs0, ev0, q_i1, obs1, ev1, q_l, t_q, s0, s1, s2, s3,
             q_x0, ev_x0, ev_lut);

    // Clock initial-value flops
    ck_i = 1;
    #1;
    $display("init_ck: i0=%b/%b(%0d) i1=%b/%b(%0d)",
             q_i0, obs0, ev0, q_i1, obs1, ev1);

    // Release async clear, test clock, enable, preset, (0x), z/x, notifier
    clr_n = 1;
    #1 $display("ar_rel: q_ar=%b", q_ar);
    d = 1; ck = 1;
    #1 $display("ar_c1: q_ar=%b", q_ar);
    ck = 0; d = 0; en = 0;
    #1 ck = 1;
    #1 $display("ar_dis: q_ar=%b", q_ar);
    ck = 0; en = 1; d = 1;
    #1 ck = 1'bx;
    #1 $display("ar_0x: q_ar=%b", q_ar);
    ck = 0;
    #1 d = 1'bz;
    #1 ck = 1;
    #1 $display("ar_z: q_ar=%b", q_ar);
    pre_n = 0;
    #1 $display("ar_pre: q_ar=%b", q_ar);
    pre_n = 1;
    #1 notif = 1;
    #1 $display("ar_notif: q_ar=%b", q_ar);
    clr_n = 0;
    #1 clr_n = 1;
    #1 $display("ar_clr: q_ar=%b", q_ar);

    // Test latch
    ld = 1; len = 1;
    #1 $display("l1: q_l=%b", q_l);
    len = 0; ld = 0;
    #1 $display("l2: q_l=%b", q_l);
    len = 1;
    #1 $display("l3: q_l=%b", q_l);
    len = 1'bx;
    #1 $display("l4: q_l=%b", q_l);

    // Test toggle feedback loop (6 cycles)
    t_clr = 1;
    for (i = 0; i < 6; i = i + 1) begin
      #1 t_ck = 1;
      #1 $display("tff[%0d]: q=%b", i, t_q);
      #1 t_ck = 0;
    end

    // Test 4-stage shift register: shift in 1, 0, 1, 1, 0, 0
    s_clr = 1;
    for (i = 0; i < 6; i = i + 1) begin
      s_in = (i == 0 || i == 2 || i == 3) ? 1'b1 : 1'b0;
      #1 s_ck = 1;
      #1 $display("sr[%0d]: %b%b%b%b", i, s0, s1, s2, s3);
      #1 s_ck = 0;
    end

    // Test Active-region update vs NBA: at #0 after posedge a_ck,
    // a_q and a_lq must already reflect a_d while a_nba still holds old value
    a_clr = 1;
    for (i = 0; i < 4; i = i + 1) begin
      a_d = (i == 0 || i == 2) ? 1'b1 : 1'b0;
      #1 a_ck = 1;
      #1 $display("act_post[%0d]: udp=%b lat=%b nba=%b", i, a_q, a_lq, a_nba);
      #1 a_ck = 0;
    end

    // Test x-init sequential UDP later transition (no t=0 event, then real event)
    x_clr = 1'b0;
    #1 $display("x0_clr: q_x0=%b lut=%b ev=%0d/%0d", q_x0, lut_x0, ev_x0, ev_lut);

    // Test z <-> x input transitions:
    //   without initial: z -> x evaluates table (no edge/level match -> x)
    //   with initial:    z -> x has no normalized change -> holds value
    zx_clr = 1'b1;
    #1 zx_d = 1'b1; zx_ck = 1'b1;
    #1 zx_ck = 1'b0;
    #1 zx_d = 1'bz;
    #1 $display("zx_z: q_zx=%b q_zxi=%b", q_zx, q_zxi);
    zx_d = 1'bx;
    #1 $display("zx_x: q_zx=%b q_zxi=%b", q_zx, q_zxi);
    // Re-latch 1 and test x -> z as well
    zx_d = 1'b1;
    #1 zx_ck = 1'b1;
    #1 zx_ck = 1'b0;
    #1 zx_d = 1'bx;
    #1 $display("xz_x: q_zx=%b q_zxi=%b", q_zx, q_zxi);
    zx_d = 1'bz;
    #1 $display("xz_z: q_zx=%b q_zxi=%b", q_zx, q_zxi);

    $finish;
  end
endmodule
