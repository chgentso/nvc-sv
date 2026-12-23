export "DPI-C" task fill_buf;
export "DPI-C" function sum_buf;

task fill_buf(input int seed, output logic [7:0] buf_out[16]);
  for (int i = 0; i < 16; i++)
    buf_out[i] = seed + i;
endtask

function int sum_buf(input logic [7:0] buf_in[16]);
  automatic int total = 0;
  for (int i = 0; i < 16; i++)
    total += buf_in[i];
  return total;
endfunction

module svdpiexp_unpack1;
  logic [7:0] data[16];
  int total;

  initial begin
    fill_buf(10, data);
    total = sum_buf(data);
    // sum(10..25) = 16 * 35 / 2 = 280
    if (data[0] !== 8'd10 || data[15] !== 8'd25 || total !== 280)
      $fatal(1, "data[0]=%0d data[15]=%0d total=%0d", data[0], data[15], total);
    $display("PASSED");
  end
endmodule
