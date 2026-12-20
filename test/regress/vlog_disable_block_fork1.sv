// Test disabling a named begin block with join_none children (per-instance)
// and reentrant disable of a named fork in an automatic task
module vlog_dis_child(input bit kill, output bit survived, output bit done);
  initial begin : blk
    fork
      begin
        #5;
        survived = 1'b1;
      end
    join_none
    if (kill) begin
      #1;
      disable blk;
    end
    else
      #6;
    done = 1'b1;
  end
endmodule

module vlog_disable_block_fork1;
  bit s0, d0, s1, d1;
  vlog_dis_child c0(.kill(1'b1), .survived(s0), .done(d0));
  vlog_dis_child c1(.kill(1'b0), .survived(s1), .done(d1));

  bit [1:0] surv = 2'b00;
  bit [1:0] tdone = 2'b00;
  task automatic run(input int id, input bit do_dis);
    fork : fblk
      begin
        if (do_dis) begin
          #1;
          disable fblk;
        end
        else begin
          #6;
          surv[id] = 1'b1;
        end
      end
    join
    tdone[id] = 1'b1;
  endtask

  initial begin
    fork
      run(0, 1'b1);
      run(1, 1'b0);
    join
    #2;
    if (tdone !== 2'b11 || surv !== 2'b00)
      $fatal(1, "reentrant tdone=%b surv=%b", tdone, surv);
    #8;
    if (d0 !== 1'b0 || d1 !== 1'b1 || s0 !== 1'b0 || s1 !== 1'b1)
      $fatal(1, "inst d=%b%b s=%b%b", d0, d1, s0, s1);
    $display("PASSED");
  end
endmodule
