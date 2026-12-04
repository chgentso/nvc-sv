module time0;
  reg a, b, c;
  event e;
  reg [3:0] r;
  always @(a or b) r = 1;               // Runs at time zero
  always @* r = a;                      // Runs at time zero
  always_comb r = b;                    // Own rules
  always @(posedge c or a) r = 2;       // Mixed list
  always @(a) #1 r = 3;                 // Delay inside
  always @(a iff b) r = 4;              // iff
  always @(e) r = 5;                    // Named event
  always @(a) begin r = 6; @(b); end    // Event control inside
  always @(a, b) begin                  // Runs at time zero
    if (a) r = 7;
    else r = 8;
  end
  always @(negedge c) r = 9;            // Edge
  always begin @(a); r = 10; end        // Not a leading event control
  always_latch if (a) r = b;            // Own rules
endmodule
