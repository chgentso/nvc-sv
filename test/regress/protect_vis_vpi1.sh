set -xe

# IEEE 1735 VPI visibility: vpiProtected==1, ports + viewport visible, internals hidden

mk_1735 keygen key.pem 2048 || exit 0

cat > rights.txt <<'EOF'
begin_commonblock
control decryption = (activity == "simulation")
viewport = (object = "vp_sig", access = "read")
end_commonblock
EOF

cat > ip.sv <<'EOF'
module prot_vpi_ip (
   input  logic [7:0] a,
   output logic [7:0] y
);
   logic [7:0] secret_vpi_reg;
   logic [7:0] vp_sig;
   assign secret_vpi_reg = a + 8'h1;
   assign vp_sig = ~a;
   assign y = secret_vpi_reg;
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --rights-file rights.txt \
   --in ip.sv --out ip.vp
rm -f ip.sv

cat > tb.sv <<'EOF'
module tb_vpi;
   logic [7:0] a = 8'h10;
   logic [7:0] y;
   prot_vpi_ip u_ip (.a(a), .y(y));
   initial begin
      #1 $finish;
   end
endmodule
EOF

cat > check_vpi.c <<'EOF'
#include "vpi_user.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static PLI_INT32 on_start(p_cb_data data) {
   (void)data;
   vpiHandle inst = vpi_handle_by_name("tb_vpi.u_ip", NULL);
   if (!inst) { printf("FAIL: no u_ip\n"); exit(1); }
   if (vpi_get(vpiProtected, inst) != 1) {
      printf("FAIL: vpiProtected != 1\n"); exit(1);
   }
   if (vpi_handle_by_name("tb_vpi.u_ip.secret_vpi_reg", NULL) != NULL) {
      printf("FAIL: secret_vpi_reg visible by name\n"); exit(1);
   }
   if (vpi_handle_by_name("tb_vpi.u_ip.vp_sig", NULL) == NULL) {
      printf("FAIL: vp_sig viewport hidden\n"); exit(1);
   }
   vpiHandle it = vpi_iterate(vpiNet, inst);
   if (it) {
      vpiHandle h;
      while ((h = vpi_scan(it)) != NULL) {
         const char *nm = vpi_get_str(vpiName, h);
         if (nm && strcmp(nm, "secret_vpi_reg") == 0) {
            printf("FAIL: secret_vpi_reg visible via vpi_iterate\n"); exit(1);
         }
      }
   }
   it = vpi_iterate(vpiReg, inst);
   if (it) {
      vpiHandle h;
      while ((h = vpi_scan(it)) != NULL) {
         const char *nm = vpi_get_str(vpiName, h);
         if (nm && strcmp(nm, "secret_vpi_reg") == 0) {
            printf("FAIL: secret_vpi_reg visible via vpiReg iterate\n"); exit(1);
         }
      }
   }
   vpiHandle port_it = vpi_iterate(vpiPort, inst);
   int nports = 0;
   if (port_it) {
      while (vpi_scan(port_it) != NULL) nports++;
   }
   if (nports < 2) {
      printf("FAIL: expected >= 2 ports, got %d\n", nports); exit(1);
   }
   printf("VPI_PROTECT_OK\n");
   return 0;
}

static void reg_cb(void) {
   s_cb_data cb = { .reason = cbStartOfSimulation, .cb_rtn = on_start };
   vpi_register_cb(&cb);
}

void (*vlog_startup_routines[])(void) = { reg_cb, NULL };
EOF

INCDIR=$TESTDIR/../src/vpi
if [ ! -f "$INCDIR/vpi_user.h" ]; then
   INCDIR=$(dirname "$(which nvc)")/../include
fi
gcc -shared -fPIC -I"$INCDIR" check_vpi.c -o check_vpi.vpi

nvc --protect-key=key.pem -a ip.vp tb.sv -e tb_vpi -r --load=./check_vpi.vpi > vpi_out.txt
grep -q "VPI_PROTECT_OK" vpi_out.txt
