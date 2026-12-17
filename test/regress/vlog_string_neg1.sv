// An operator expression assigned to a string is evaluated with its own
// type and then converted
module vlog_string_neg1;
  typedef struct { int kind; string tag; } rec_t;
  rec_t r = '{kind: 1, tag: (-1)};
  string s = -1;
  string t;
  initial begin
    t = ~8'hbe;
    $display("%s %0d %0d", t, s.len() > 0, r.tag.len() > 0);
    $display("PASSED");
  end
endmodule
