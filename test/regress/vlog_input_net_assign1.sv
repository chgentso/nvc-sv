// Continuous assignments (weak and strong) to input-port nets.

module in_weak_implicit(input a, output y);
  assign (weak0, weak1) a = 1'b0;
  assign y = a;
endmodule

module in_weak_wire(input wire [3:0] d, output [3:0] q);
  assign (weak0, weak1) d = 4'b0101;
  assign q = d;
endmodule

module in_weak_logic(input logic [1:0] v, output [1:0] o);
  assign (weak0, weak1) v = 2'b10;
  assign o = v;
endmodule

module in_strong_contend(input s, output y);
  assign s = 1'b0;
  assign y = s;
endmodule

module in_mid_strong_rtl(input x, output y);
  in_strong_contend u(.s(x), .y(y));
endmodule

module in_mid_weak_rtl(input x, output y);
  in_weak_implicit u(.a(x), .y(y));
endmodule

module in_nansi_implicit(a, y);
  input  a;
  output y;
  assign (weak0, weak1) a = 1'b1;
  assign y = a;
endmodule

module in_nansi_wire(a, y);
  input wire a;
  output     y;
  assign (weak0, weak1) a = 1'b0;
  assign y = a;
endmodule

module in_weak_unpacked(input wire [3:0] a [0:1], output [3:0] y0, output [3:0] y1);
  assign (weak0, weak1) a[0] = 4'b0011;
  assign (weak0, weak1) a[1] = 4'b1100;
  assign y0 = a[0];
  assign y1 = a[1];
endmodule

module vlog_input_net_assign1(input top_in);
  assign (weak0, weak1) top_in = 1'b0;

  // 1. Implicit input net with weak pull-down
  wire w1 = 1'b1;
  wire w0 = 1'b0;
  wire wz = 1'bz;
  wire y_w1, y_w0, y_wz, y_unconn, y_reg;
  reg  r_in;

  in_weak_implicit u_w1 (.a(w1), .y(y_w1));
  in_weak_implicit u_w0 (.a(w0), .y(y_w0));
  in_weak_implicit u_wz (.a(wz), .y(y_wz));
  in_weak_implicit u_nc (.y(y_unconn));
  in_weak_implicit u_rg (.a(r_in), .y(y_reg));

  // 2. Wide input wire with per-bit resolution against parent reg
  reg  [3:0] r_wide;
  wire [3:0] q_wide;
  in_weak_wire u_wide (.d(r_wide), .q(q_wide));

  // 3. input logic port with dynamic tri-state wire driver
  reg        en;
  wire [1:0] wl = {en ? 1'b0 : 1'bz, 1'bz};
  wire [1:0] o_logic;
  in_weak_logic u_logic (.v(wl), .o(o_logic));

  // 4. Strong assign contention on wire and reg, direct and through RTL wrapper
  reg  drv_s, r_strong;
  wire ws = drv_s;
  wire y_sw, y_sr, y_ms, y_mw, y_ms_r, y_mw_r;
  reg  drv_ms, drv_mw, r_ms, r_mw;
  wire w_ms = drv_ms;
  wire w_mw = drv_mw;

  in_strong_contend u_sw   (.s(ws), .y(y_sw));
  in_strong_contend u_sr   (.s(r_strong), .y(y_sr));
  in_mid_strong_rtl u_ms   (.x(w_ms), .y(y_ms));
  in_mid_weak_rtl   u_mw   (.x(w_mw), .y(y_mw));
  in_mid_strong_rtl u_ms_r (.x(r_ms), .y(y_ms_r));
  in_mid_weak_rtl   u_mw_r (.x(r_mw), .y(y_mw_r));

  // 5. Non-ANSI input and input wire ports
  reg  drv_n1, drv_n2;
  wire wn1 = drv_n1;
  wire wn2 = drv_n2;
  wire y_n1, y_n2;
  in_nansi_implicit u_n1 (.a(wn1), .y(y_n1));
  in_nansi_wire     u_n2 (.a(wn2), .y(y_n2));

  // 6. Unpacked array input wire driven by parent reg array
  reg  [3:0] r_arr [0:1];
  wire [3:0] y_arr0, y_arr1;
  in_weak_unpacked u_arr (.a(r_arr), .y0(y_arr0), .y1(y_arr1));

  initial begin
    r_in     = 1'b1;
    r_wide   = 4'b1010;
    en       = 1'b1;
    drv_s    = 1'b1;
    r_strong = 1'b1;
    drv_ms   = 1'b1;
    drv_mw   = 1'b1;
    r_ms     = 1'b1;
    r_mw     = 1'b1;
    drv_n1   = 1'b0;
    drv_n2   = 1'b1;
    r_arr[0] = 4'b10zz;
    r_arr[1] = 4'bzz01;
    #1;

    if (top_in !== 1'b0) $fatal(1, "FAIL top_in=%b", top_in);
    if (y_w1 !== 1'b1 || w1 !== 1'b1) $fatal(1, "FAIL w1 y=%b w=%b", y_w1, w1);
    if (y_w0 !== 1'b0 || w0 !== 1'b0) $fatal(1, "FAIL w0 y=%b w=%b", y_w0, w0);
    if (y_wz !== 1'b0 || wz !== 1'b0) $fatal(1, "FAIL wz y=%b w=%b", y_wz, wz);
    if (y_unconn !== 1'b0) $fatal(1, "FAIL unconn y=%b", y_unconn);
    if (y_reg !== 1'b1 || r_in !== 1'b1) $fatal(1, "FAIL r_in=1 y=%b r=%b", y_reg, r_in);
    if (q_wide !== 4'b1010 || r_wide !== 4'b1010)
      $fatal(1, "FAIL wide1 q=%b r=%b", q_wide, r_wide);
    if (o_logic !== 2'b00) $fatal(1, "FAIL logic en=1 o=%b", o_logic);
    if (y_sw !== 1'bx || ws !== 1'bx) $fatal(1, "FAIL strong wire y=%b w=%b", y_sw, ws);
    if (y_sr !== 1'bx || r_strong !== 1'b1)
      $fatal(1, "FAIL strong reg y=%b r=%b", y_sr, r_strong);
    if (y_ms !== 1'bx) $fatal(1, "FAIL mid strong 1 y=%b", y_ms);
    if (y_mw !== 1'b1) $fatal(1, "FAIL mid weak 1 y=%b", y_mw);
    if (y_ms_r !== 1'bx || r_ms !== 1'b1)
      $fatal(1, "FAIL mid strong reg 1 y=%b r=%b", y_ms_r, r_ms);
    if (y_mw_r !== 1'b1 || r_mw !== 1'b1)
      $fatal(1, "FAIL mid weak reg 1 y=%b r=%b", y_mw_r, r_mw);
    if (y_n1 !== 1'b0) $fatal(1, "FAIL nansi1 0 y=%b", y_n1);
    if (y_n2 !== 1'b1) $fatal(1, "FAIL nansi2 1 y=%b", y_n2);
    if (y_arr0 !== 4'b1011 || r_arr[0] !== 4'b10zz)
      $fatal(1, "FAIL arr0 y=%b r=%b", y_arr0, r_arr[0]);
    if (y_arr1 !== 4'b1101 || r_arr[1] !== 4'bzz01)
      $fatal(1, "FAIL arr1 y=%b r=%b", y_arr1, r_arr[1]);

    // Release drivers to Z / flip values
    r_in     = 1'bz;
    r_wide   = 4'b1z0z;
    en       = 1'b0;
    drv_s    = 1'b0;
    r_strong = 1'b0;
    drv_ms   = 1'b0;
    drv_mw   = 1'bz;
    r_ms     = 1'bz;
    r_mw     = 1'bz;
    drv_n1   = 1'bz;
    drv_n2   = 1'bz;
    r_arr[0] = 4'bzzzz;
    r_arr[1] = 4'b0101;
    #1;

    if (y_reg !== 1'b0 || r_in !== 1'bz) $fatal(1, "FAIL r_in=z y=%b r=%b", y_reg, r_in);
    if (q_wide !== 4'b1101 || r_wide !== 4'b1z0z)
      $fatal(1, "FAIL wide2 q=%b r=%b", q_wide, r_wide);
    if (o_logic !== 2'b10) $fatal(1, "FAIL logic en=0 o=%b", o_logic);
    if (y_sw !== 1'b0 || ws !== 1'b0) $fatal(1, "FAIL strong wire 0 y=%b w=%b", y_sw, ws);
    if (y_sr !== 1'b0 || r_strong !== 1'b0)
      $fatal(1, "FAIL strong reg 0 y=%b r=%b", y_sr, r_strong);
    if (y_ms !== 1'b0) $fatal(1, "FAIL mid strong 0 y=%b", y_ms);
    if (y_mw !== 1'b0) $fatal(1, "FAIL mid weak z y=%b", y_mw);
    if (y_ms_r !== 1'b0 || r_ms !== 1'bz)
      $fatal(1, "FAIL mid strong reg z y=%b r=%b", y_ms_r, r_ms);
    if (y_mw_r !== 1'b0 || r_mw !== 1'bz)
      $fatal(1, "FAIL mid weak reg z y=%b r=%b", y_mw_r, r_mw);
    if (y_n1 !== 1'b1) $fatal(1, "FAIL nansi1 z y=%b", y_n1);
    if (y_n2 !== 1'b0) $fatal(1, "FAIL nansi2 z y=%b", y_n2);
    if (y_arr0 !== 4'b0011 || r_arr[0] !== 4'bzzzz)
      $fatal(1, "FAIL arr0 z y=%b r=%b", y_arr0, r_arr[0]);
    if (y_arr1 !== 4'b0101 || r_arr[1] !== 4'b0101)
      $fatal(1, "FAIL arr1 5 y=%b r=%b", y_arr1, r_arr[1]);

    // Check Z on strong contention and all-Z on wide reg
    r_in     = 1'b0;
    r_wide   = 4'bzzzz;
    drv_s    = 1'bz;
    r_strong = 1'bz;
    drv_ms   = 1'bz;
    #1;

    if (y_reg !== 1'b0 || r_in !== 1'b0) $fatal(1, "FAIL r_in=0 y=%b r=%b", y_reg, r_in);
    if (q_wide !== 4'b0101 || r_wide !== 4'bzzzz)
      $fatal(1, "FAIL wide3 q=%b r=%b", q_wide, r_wide);
    if (y_sw !== 1'b0 || ws !== 1'b0) $fatal(1, "FAIL strong wire z y=%b w=%b", y_sw, ws);
    if (y_sr !== 1'b0 || r_strong !== 1'bz)
      $fatal(1, "FAIL strong reg z y=%b r=%b", y_sr, r_strong);
    if (y_ms !== 1'b0) $fatal(1, "FAIL mid strong z y=%b", y_ms);

    $display("PASSED");
    $finish;
  end
endmodule
