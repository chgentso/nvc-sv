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
