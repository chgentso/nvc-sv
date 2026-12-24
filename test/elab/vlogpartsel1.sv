module rev_sub #(
  parameter int HI = 1,
  parameter int LO = 2,
  parameter int DEAD = 1
) (
  input  logic [7:0] a,
  output logic [3:0] y
);
  always @* begin
    if (DEAD)
      y = a[3:0];
    else
      y = a[HI:LO];     // Error only when DEAD == 0
  end
endmodule

module vlogpartsel1;
  logic [7:0] a;
  logic [3:0] y_ok, y_bad;

  rev_sub #(.HI(1), .LO(2), .DEAD(1)) u_ok  (.a(a), .y(y_ok));
  rev_sub #(.HI(1), .LO(2), .DEAD(0)) u_bad (.a(a), .y(y_bad));
endmodule
