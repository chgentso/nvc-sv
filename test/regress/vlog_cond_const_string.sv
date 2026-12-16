module vlog_cond_const_string;
  localparam string P = "a", Q = "b";
  logic c = 1;
  string s = "a";
  logic [15:0] r;

  initial begin
    if (s != (c ? "a" : "b")) $fatal(1, "literals");
    if (s != (c ? P : Q)) $fatal(1, "localparams");
    if (s == (!c ? P : Q)) $fatal(1, "else");
    r = c ? "ab" : "cd";
    if (r !== 16'h6162) $fatal(1, "integral %h", r);
    $display("PASSED");
  end
endmodule
