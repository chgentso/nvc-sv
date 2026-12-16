module svstrvec1;
  reg a, b;
  wire [1:0] value;
  reg [87:0] s;
  assign (weak0, weak1) value[1] = a;
  assign (pull0, pull1) value[0] = b;
  reg [2:0] v3 = 3'b101;
  initial begin
    a = 0; b = 1;
    #1;
    $sformat(s, "%v", value);
    if (s !== "We0_Pu1") $fatal(1, "FAIL1 [%s]", s);
    a = 1; b = 0;
    #1;
    $sformat(s, "%v", value);
    if (s !== "We1_Pu0") $fatal(1, "FAIL2 [%s]", s);
    $sformat(s, "%v", v3);
    if (s !== "St1_St0_St1") $fatal(1, "FAIL3 [%s]", s);
    $display("PASSED");
  end
endmodule
