// Verify assignment patterns in static type casts (IEEE 1800-2023 10.8),
// type(expr)'{...} pattern prefixes, and parenthesized nested default patterns.

module vlog_pat_cast_type1;
  typedef int da_t[];
  typedef struct { int a; int b; } pair_t;

  pair_t sample;
  localparam pair_t P_TYPE = type(sample)'{11, 22};

  logic [7:0] grid [2][3];

  initial begin
    da_t arr;
    arr = da_t'('{10, 20, 30});
    if (arr.size() !== 3 || arr[0] !== 10 || arr[2] !== 30)
      $fatal(1, "cast pattern mismatch: size=%0d", arr.size());

    if (P_TYPE.a !== 11 || P_TYPE.b !== 22)
      $fatal(1, "type() pattern mismatch: %0d %0d", P_TYPE.a, P_TYPE.b);

    grid = '{default:('{default:8'h5a})};
    if (grid[0][0] !== 8'h5a || grid[1][2] !== 8'h5a)
      $fatal(1, "nested default pattern mismatch: %h %h", grid[0][0], grid[1][2]);

    $display("PASSED");
  end
endmodule
