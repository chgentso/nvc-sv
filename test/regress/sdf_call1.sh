set -xe

# $sdf_annotate is collected at elaboration: at run time the task does
# nothing, with a file that is not read or one that does not exist

cat >call1.v <<'EOF2'
module rbuf (output y, input a);
  assign y = a;
endmodule

module call1;
  reg a = 0;
  wire y;
  rbuf u1 (.y(y), .a(a));
  initial begin
    $sdf_annotate("nonexistent.sdf", u1);
    a = 1;
    #1 $display("y=%b", y);
  end
endmodule
EOF2

nvc --work=w -a call1.v -e call1 -r >out.txt
grep -F 'y=1' out.txt
