module vlog_tlab_wide_loop1;
  logic [127:0] acc;
  string s;

  task automatic step_wait(input int i, inout logic [127:0] v);
    logic [127:0] add;
    begin
      add = {32'(i + 1), 32'(i * 3), 32'(i * 5), 32'(i * 7)};
      #1;
      v = v ^ add;
    end
  endtask

  initial begin
    logic [127:0] cur;
    logic [127:0] exp;
    cur = 128'h0123_4567_89ab_cdef_fedc_ba98_7654_3210;
    exp = cur;

    for (int i = 0; i < 64; i++) begin
      step_wait(i, cur);
      exp = exp ^ {32'(i + 1), 32'(i * 3), 32'(i * 5), 32'(i * 7)};
      // Force TLAB traffic in the same loop
      s = $sformatf("iter=%0d val=%032h", i, cur);
      if (cur !== exp) begin
        $display("FAIL i=%0d cur=%032h exp=%032h", i, cur, exp);
        $fatal(1);
      end
    end

    acc = cur;
    $display("PASSED");
    $finish;
  end
endmodule
