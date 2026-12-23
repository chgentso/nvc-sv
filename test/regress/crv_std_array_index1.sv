// Test std::randomize with multi-dimensional fixed unpacked arrays,
// partial-indexed array-slice equality/inequality, and random array indices.
module crv_std_array_index1;
  bit [7:0] row[2];
  bit [7:0] grid[4][2];
  bit [7:0] elem;
  bit [7:0] q[$];
  int       idx;
  int       ok;

  task automatic check_local();
    automatic bit [7:0] lrow[2];
    automatic bit [7:0] lgrid[3][2];
    automatic int lidx;
    automatic int lok;

    repeat (15) begin
      lok = std::randomize(lrow, lgrid, lidx) with {
        lidx inside {[0:2]};
        lrow == lgrid[lidx];
      };
      if (lok != 1 || lrow != lgrid[lidx])
        $fatal(1, "local slice equality failed");
    end

    repeat (15) begin
      lok = std::randomize(lrow, lgrid, lidx) with {
        lidx inside {[0:2]};
        lrow != lgrid[lidx];
      };
      if (lok != 1 || lrow == lgrid[lidx])
        $fatal(1, "local slice inequality failed");
    end
  endtask

  initial begin
    repeat (20) begin
      ok = std::randomize(row, grid, idx) with {
        idx inside {[0:3]};
        row == grid[idx];
      };
      if (ok != 1 || row != grid[idx])
        $fatal(1, "signal slice equality failed");
    end

    repeat (20) begin
      ok = std::randomize(elem, grid, idx) with {
        idx inside {[0:3]};
        elem == grid[idx][1];
      };
      if (ok != 1 || elem != grid[idx][1])
        $fatal(1, "2D element index failed");
    end

    repeat (20) begin
      q = {8'h11, 8'h22, 8'h33, 8'h44};
      ok = std::randomize(elem, q, idx) with {
        idx inside {[0:3]};
        elem == q[idx];
      };
      if (ok != 1 || elem != q[idx])
        $fatal(1, "queue random index failed");
    end

    check_local();
    $display("PASSED");
  end
endmodule
