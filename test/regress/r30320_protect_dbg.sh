set -xe

# R32-2: VPI debug extensions must not leak protected statements, frame symbols,
# frame variables, connections, or process signals without PROT_VIS_DEBUG/VPI.

mk_1735 keygen key.pem 2048 || exit 0

cat > t2.sv <<'EOF'
module t2;
   function automatic int secret_fn(int x);
      int local_secret_var;
      local_secret_var = x * 7 + 3;
      return local_secret_var;
   endfunction
   logic [7:0] secret_reg;
   initial begin
      secret_reg = 8'h5a;
      if (secret_fn(6) == 45)
         $display("FUNC_OK");
      #1 $finish;
   end
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --in t2.sv --out t2.vp
rm -f t2.sv

cat > check_dbg.c <<'EOF'
#include "vpi_user.h"
#include "vpi_ext_nvc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int leaks = 0;

static void on_diag(int severity, const char *text, const char *file,
                    int line, void *ud) {
   (void)severity; (void)text; (void)line; (void)ud;
   if (file != NULL) {
      printf("LEAK_DIAG_FILE %s\n", file);
      leaks++;
   }
}

static void on_var(const vpi_nvc_var_t *v, void *ud) {
   (void)ud;
   printf("LEAK_VAR name=%s\n", v->name ? v->name : "?");
   leaks++;
}

static void on_frame(const vpi_nvc_frame_t *f, void *ud) {
   (void)ud;
   if (f->symbol && (strstr(f->symbol, "secret_fn") || strstr(f->symbol, "initial#"))) {
      printf("LEAK_SYM %s\n", f->symbol);
      leaks++;
   }
   if (f->name && (strstr(f->name, "secret_fn") || strstr(f->name, "initial#"))) {
      printf("LEAK_NAME %s\n", f->name);
      leaks++;
   }
   if (f->file != NULL) {
      printf("LEAK_FILE %s\n", f->file);
      leaks++;
   }
}

static void on_stmt(const char *file, int line, const char *process,
                    const char *scope, void *ud) {
   (void)ud;
   printf("LEAK_STMT file=%s line=%d proc=%s scope=%s\n",
          file ? file : "?", line, process ? process : "?", scope ? scope : "?");
   leaks++;
   vpi_nvc_get_frames(on_frame, NULL);
   vpi_nvc_frame_variables(0, on_var, NULL);
}

static void on_conn(const vpi_nvc_conn_t *c, void *ud) {
   (void)ud;
   printf("LEAK_CONN name=%s scope=%s\n",
          c->name ? c->name : "?", c->scope ? c->scope : "?");
   leaks++;
}

static void on_psig(const vpi_nvc_procsig_t *ps, void *ud) {
   (void)ud;
   printf("LEAK_PSIG path=%s\n", ps->path ? ps->path : "?");
   leaks++;
}

static PLI_INT32 on_start(p_cb_data cb) {
   (void)cb;
   int rc = vpi_nvc_connections("t2 secret_reg", 0, 0, on_conn, NULL);
   if (rc >= 0) {
      printf("LEAK_CONN_RC=%d\n", rc);
      leaks++;
   }
   int prc = vpi_nvc_process_signals("t2", "initial#10#2", on_psig, NULL);
   if (prc >= 0) {
      printf("LEAK_PSIG_RC=%d\n", prc);
      leaks++;
   }
   vpi_nvc_set_diag_cb(on_diag, NULL);
   vpi_nvc_set_stmt_cb(on_stmt, NULL);
   vpi_nvc_stmt_step(1);
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb) {
   (void)cb;
   if (leaks != 0) {
      printf("FAIL: %d leaks\n", leaks);
      exit(1);
   }
   printf("PROTECT_DBG_OK\n");
   return 0;
}

static void reg(void) {
   s_cb_data cb1 = { .reason = cbStartOfSimulation, .cb_rtn = on_start };
   s_cb_data cb2 = { .reason = cbEndOfSimulation, .cb_rtn = on_end };
   vpi_register_cb(&cb1);
   vpi_register_cb(&cb2);
}

void (*vlog_startup_routines[])(void) = { reg, NULL };
EOF

INCDIR=$TESTDIR/../src/vpi
if [ ! -f "$INCDIR/vpi_user.h" ]; then
   INCDIR=$(dirname "$(which nvc)")/../include
fi
gcc -shared -fPIC -I"$INCDIR" check_dbg.c -o check_dbg.vpi

nvc --std=2019 --protect-key=key.pem -a t2.vp -e t2 --debug-stmts
nvc --std=2019 --protect-key=key.pem -r t2 --debug-stmts --load=./check_dbg.vpi > out.txt 2>&1
grep -q "FUNC_OK" out.txt
grep -q "PROTECT_DBG_OK" out.txt

# Bug #1: hidden child scope inside !PROT_R_CHILD_VISIBLE parent must deny
# child ports and child viewports in vpi_nvc_connections, and conn_report
# (RT_CONN_PORT) on outer ports must not leak the hidden child path.
cat > conn_rights.txt <<'EOF'
begin_commonblock
control decryption = (activity == "simulation")
viewport = (object = "vp_tap", access = "read")
end_commonblock
EOF

cat > conn_ip.sv <<'EOF'
module conn_sub (input logic [7:0] a, output logic [7:0] y);
   logic [7:0] vp_tap;
   assign vp_tap = a ^ 8'h33;
   assign y = vp_tap;
endmodule

module conn_ip (input logic [7:0] port_a, output logic [7:0] port_y);
   logic [7:0] vp_tap;
   assign vp_tap = ~port_a;
   conn_sub u_sub (.a(port_a), .y(port_y));
endmodule
EOF

mk_1735 encrypt --key key.pem --lang sv --rights-file conn_rights.txt \
   --in conn_ip.sv --out conn_ip.vp
rm -f conn_ip.sv

cat > tb_conn.sv <<'EOF'
module tb_conn;
   logic [7:0] a = 8'h12, y;
   conn_ip u_ip (.port_a(a), .port_y(y));
   initial begin
      #1 if (y !== (8'h12 ^ 8'h33)) $fatal(1, "bad y=%h", y);
      #1 $finish;
   end
endmodule
EOF

cat > check_conn.c <<'EOF'
#include "vpi_user.h"
#include "vpi_ext_nvc.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int leaks = 0;

static void on_denied_conn(const vpi_nvc_conn_t *c, void *ud) {
   (void)ud;
   printf("LEAK_DENIED scope=%s other=%s\n",
          c->scope ? c->scope : "?", c->other ? c->other : "?");
   leaks++;
}

static void on_outer_conn(const vpi_nvc_conn_t *c, void *ud) {
   (void)ud;
   if ((c->scope && strstr(c->scope, "u_sub"))
       || (c->other && strstr(c->other, "u_sub"))
       || (c->name && strstr(c->name, "u_sub"))) {
      printf("LEAK_CHILD_PORT scope=%s other=%s name=%s\n",
             c->scope ? c->scope : "?",
             c->other ? c->other : "?",
             c->name ? c->name : "?");
      leaks++;
   }
}

static PLI_INT32 on_start(p_cb_data cb) {
   (void)cb;
   // Ports and viewports of hidden child u_sub must be denied
   if (vpi_nvc_connections("tb_conn u_ip u_sub a", 0, 0, on_denied_conn, NULL) >= 0) {
      printf("LEAK_SUB_PORT_A\n");
      leaks++;
   }
   if (vpi_nvc_connections("tb_conn u_ip u_sub y", 0, 0, on_denied_conn, NULL) >= 0) {
      printf("LEAK_SUB_PORT_Y\n");
      leaks++;
   }
   if (vpi_nvc_connections("tb_conn u_ip u_sub vp_tap", 0, 0, on_denied_conn, NULL) >= 0) {
      printf("LEAK_SUB_VP\n");
      leaks++;
   }
   // Outer ports and viewport of u_ip are allowed, but must not leak u_sub
   if (vpi_nvc_connections("tb_conn u_ip port_y", 0, 0, on_outer_conn, NULL) < 0) {
      printf("FAIL_OUTER_PORT_Y\n");
      leaks++;
   }
   if (vpi_nvc_connections("tb_conn u_ip port_a", 0, 0, on_outer_conn, NULL) < 0) {
      printf("FAIL_OUTER_PORT_A\n");
      leaks++;
   }
   if (vpi_nvc_connections("tb_conn u_ip vp_tap", 0, 0, on_outer_conn, NULL) < 0) {
      printf("FAIL_OUTER_VP\n");
      leaks++;
   }
   return 0;
}

static PLI_INT32 on_end(p_cb_data cb) {
   (void)cb;
   if (leaks != 0) {
      printf("FAIL: %d conn leaks\n", leaks);
      exit(1);
   }
   printf("PROTECT_CONN_CHILD_OK\n");
   return 0;
}

static void reg(void) {
   s_cb_data cb1 = { .reason = cbStartOfSimulation, .cb_rtn = on_start };
   s_cb_data cb2 = { .reason = cbEndOfSimulation, .cb_rtn = on_end };
   vpi_register_cb(&cb1);
   vpi_register_cb(&cb2);
}

void (*vlog_startup_routines[])(void) = { reg, NULL };
EOF

gcc -shared -fPIC -I"$INCDIR" check_conn.c -o check_conn.vpi
nvc --std=2019 --protect-key=key.pem -a conn_ip.vp tb_conn.sv -e tb_conn
nvc --std=2019 --protect-key=key.pem -r tb_conn --load=./check_conn.vpi > conn_out.txt 2>&1
grep -q "PROTECT_CONN_CHILD_OK" conn_out.txt
