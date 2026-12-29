// DPI-C regression test for packed-vector export returns and
// input-aliasing string/vector returns.
module r20320_dpi;
  export "DPI-C" function r20320_sv_l64;
  export "DPI-C" function r20320_sv_l100;
  export "DPI-C" function r20320_sv_b70;

  import "DPI-C" context function int r20320_check_vec_exports();
  import "DPI-C" function string r20320_echo_str(input string s);
  import "DPI-C" function void r20320_str_alias(input string i, output string o);
  import "DPI-C" function logic [95:0] r20320_echo_lvec(input logic [95:0] v);

  function logic [63:0] r20320_sv_l64(input int sel);
    if (sel == 0)
      return 64'h1122334455667788;
    else
      return {8'hca, 8'hxz, 16'hbabe, 16'hdead, 16'hxxxx};
  endfunction

  function logic [99:0] r20320_sv_l100();
    return 100'h9_8765_4321_0fed_cba9_8765_4321;
  endfunction

  function bit [69:0] r20320_sv_b70();
    return 70'h2a_1234_5678_9abc_def0;
  endfunction

  int errors = 0;

  initial begin
    int rc;
    string s_in, s_ret, s_out;
    logic [95:0] v_in, v_out;

    rc = r20320_check_vec_exports();
    if (rc != 0) begin
      $error("r20320_check_vec_exports failed with code %0d", rc);
      errors++;
    end

    s_in = "0123456789abcdef0123456789abcdef_long_payload";
    s_ret = r20320_echo_str(s_in);
    if (s_ret != s_in) begin
      $error("echo_str mismatch: got '%s' len=%0d", s_ret, s_ret.len());
      errors++;
    end

    r20320_str_alias(s_in, s_out);
    if (s_out != s_in) begin
      $error("str_alias mismatch: got '%s' len=%0d", s_out, s_out.len());
      errors++;
    end

    v_in = 96'h11223344_55667788_99aabbcc;
    v_out = r20320_echo_lvec(v_in);
    if (v_out !== v_in) begin
      $error("echo_lvec mismatch: got %h expected %h", v_out, v_in);
      errors++;
    end

    if (errors == 0)
      $display("PASSED");
    $finish;
  end
endmodule
