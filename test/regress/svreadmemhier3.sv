// $readmemh/$readmemb/$writememh through generate-for and instance-array indices
// Expected values: IEEE 1800-2017 21.4

module svreadmemhier3_mem #(
  parameter int WIDTH = 24,
  parameter int DEPTH = 8
);
  logic [WIDTH-1:0] mem [0:DEPTH-1];
endmodule

module svreadmemhier3_bank #(
  parameter int WIDTH = 24,
  parameter int SUBS  = 2
);
  for (genvar s = 0; s < SUBS; s++) begin : gen_sub
    svreadmemhier3_mem #(.WIDTH(WIDTH), .DEPTH(8)) u_mem ();
  end
endmodule

module svreadmemhier3;
  localparam int BASE = 0;

  // Multi-level generate-for with parameterized widths (24-bit and 72-bit)
  for (genvar b = 0; b < 2; b++) begin : gen_bank
    svreadmemhier3_bank #(.WIDTH(b == 0 ? 24 : 72), .SUBS(2)) u_bank ();
  end

  // Module instance array
  svreadmemhier3_mem #(.WIDTH(16), .DEPTH(4)) u_arr [0:1] ();

  // Generate-for with genvar index in $readmemh call
  for (genvar k = 0; k < 2; k++) begin : gen_arr_load
    int fk;
    initial begin
      #1;
      if (k == 0) begin
        fk = $fopen("rmh3_arr0.txt", "w");
        $fwrite(fk, "1234\n5678\n9abc\ndef0\n");
        $fclose(fk);
        $readmemh("rmh3_arr0.txt", u_arr[k].mem);
      end else begin
        fk = $fopen("rmh3_arr1.txt", "w");
        $fwrite(fk, "0000111100001111\n1010010110100101\n");
        $fclose(fk);
        $readmemb("rmh3_arr1.txt", u_arr[k].mem, 1, 2);
      end
    end
  end

  int f;
  initial begin
    f = $fopen("rmh3_24.txt", "w");
    $fwrite(f, "@2\nabcdef\n123456\n");
    $fclose(f);
    $readmemh("rmh3_24.txt", gen_bank[0].u_bank.gen_sub[1].u_mem.mem);

    f = $fopen("rmh3_72.txt", "w");
    $fwrite(f, "@0\n112233445566778899\nfedcba9876543210ff\n");
    $fclose(f);
    $readmemh("rmh3_72.txt", gen_bank[BASE + 1].u_bank.gen_sub[0].u_mem.mem);

    // Round-trip $writememh -> $readmemh through nested generate-for
    $writememh("rmh3_rt.txt", gen_bank[0].u_bank.gen_sub[1].u_mem.mem, 2, 3);
    gen_bank[0].u_bank.gen_sub[1].u_mem.mem[2] = '0;
    $readmemh("rmh3_rt.txt", gen_bank[0].u_bank.gen_sub[1].u_mem.mem, 2, 3);

    #2;

    if (gen_bank[0].u_bank.gen_sub[1].u_mem.mem[2] !== 24'habcdef)
      $error("gen_bank[0][1][2] = %h", gen_bank[0].u_bank.gen_sub[1].u_mem.mem[2]);
    else if (gen_bank[0].u_bank.gen_sub[1].u_mem.mem[3] !== 24'h123456)
      $error("gen_bank[0][1][3] = %h", gen_bank[0].u_bank.gen_sub[1].u_mem.mem[3]);
    else if (gen_bank[1].u_bank.gen_sub[0].u_mem.mem[0] !== 72'h112233445566778899)
      $error("gen_bank[1][0][0] = %h", gen_bank[1].u_bank.gen_sub[0].u_mem.mem[0]);
    else if (gen_bank[1].u_bank.gen_sub[0].u_mem.mem[1] !== 72'hfedcba9876543210ff)
      $error("gen_bank[1][0][1] = %h", gen_bank[1].u_bank.gen_sub[0].u_mem.mem[1]);
    else if (u_arr[0].mem[0] !== 16'h1234 || u_arr[0].mem[3] !== 16'hdef0)
      $error("u_arr[0] = %h %h", u_arr[0].mem[0], u_arr[0].mem[3]);
    else if (u_arr[1].mem[1] !== 16'h0f0f || u_arr[1].mem[2] !== 16'ha5a5)
      $error("u_arr[1] = %h %h", u_arr[1].mem[1], u_arr[1].mem[2]);
    else
      $display("PASSED");
  end
endmodule
