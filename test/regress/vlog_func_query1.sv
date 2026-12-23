// Array query functions ($size, $left, $right, $dimensions) on a function's
// implicit return variable, including constant functions and generate loops.
module vlog_func_query1;
  typedef struct {
    bit flag;
    int width;
  } item_t;
  typedef item_t list_t[3];
  typedef int desc_t[5:2];

  function list_t make_list;
    for (int i = 0; i < $size(make_list); i++) begin
      make_list[i].flag = i[0];
      make_list[i].width = 8 * i + 4;
    end
  endfunction

  function automatic desc_t make_desc();
    for (int i = $left(make_desc); i >= $right(make_desc); i--)
      make_desc[i] = i * 10;
  endfunction

  localparam list_t LIST = make_list();
  localparam desc_t DESC = make_desc();

  for (genvar g = 0; g < $size(LIST); g++) begin : gen_w
    logic [LIST[g].width-1:0] bus;
    initial begin
      if ($bits(bus) != 8 * g + 4)
        $fatal(1, "FAIL gen_w[%0d] bits=%0d", g, $bits(bus));
      if (LIST[g].flag !== 1'(g % 2))
        $fatal(1, "FAIL gen_w[%0d] flag", g);
    end
  end

  initial begin
    automatic list_t rt = make_list();
    if (rt != LIST)
      $fatal(1, "FAIL struct array eq");
    rt[1].width = 99;
    if (rt == LIST)
      $fatal(1, "FAIL struct array neq");
    if (DESC[5] != 50 || DESC[2] != 20)
      $fatal(1, "FAIL DESC");
    #1;
    $display("PASSED");
  end
endmodule
