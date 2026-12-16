module cmpb_bigunsized1;
  initial begin
    $display("%h", 'h9000_0000_0000_0000_0000 / 'h3000_0000_0000_0000_0000);
    $display("%h", 'h1_0000_0000);
    $display("%0d", $bits('h1_0000_0000));
    $display("%0d", $bits('h1234));
    $display("%0d", 'd123456789123456789123456789 % 1000);
    $display("%0d", $bits('d123456789123456789123456789));
    $display("%b", 'b1_0000_0000_0000_0000_0000_0000_0000_0000_1);
    $display("%0d", $bits('o7777777777777));
  end
endmodule
