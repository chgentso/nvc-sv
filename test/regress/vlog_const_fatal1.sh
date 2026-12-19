set -xe

# Constant-function $fatal during elaboration still emits its warning even
# while the constant-evaluation loop limit is active.
cat >cf_fatal.sv <<'EOT'
function integer cf_boom(input integer x);
  cf_boom = x;
  if (x == 15) $fatal(2, "cf_boom = 15");
endfunction

module cf_fatal;
  localparam integer OK = cf_boom(3);
  localparam integer BAD = cf_boom(15);
  initial $display("OK=%0d BAD=%0d", OK, BAD);
endmodule
EOT

nvc -a cf_fatal.sv 2>&1 | tee cf_fatal.out
nvc -e cf_fatal 2>&1 | tee -a cf_fatal.out
grep -q "ignored \$fatal during elaboration: cf_boom = 15" cf_fatal.out
