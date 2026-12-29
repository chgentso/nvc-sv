set -xe

# R32-5: VHPI vhpi_handle_by_name indexed-name path must not return handles for
# hidden protected array elements, and child regions are hidden without
# PROT_R_CHILD_VISIBLE.

mk_1735 keygen key.pem 2048 || exit 0

cat > rights.txt <<'EOF'
begin_commonblock
control decryption = (activity == "simulation")
viewport = (object = "vp_rec", access = "read")
end_commonblock
EOF

cat > ip.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
package rec_pkg is
   type my_rec_t is record
      field_a : std_logic;
      field_b : std_logic;
   end record;
   type my_rec_arr_t is array (0 to 1) of my_rec_t;
end package;

library ieee;
use ieee.std_logic_1164.all;
entity prot_sub_ent is
   port (a : in std_logic; y : out std_logic);
end entity;
architecture rtl of prot_sub_ent is
begin
   y <= not a;
end architecture;

library ieee;
use ieee.std_logic_1164.all;
use work.rec_pkg.all;
entity prot_arr_ip is
   port (
      a        : in std_logic;
      y        : out std_logic;
      port_rec : in my_rec_t;
      port_arr : in my_rec_arr_t
   );
end entity;
architecture rtl of prot_arr_ip is
   signal secret_sig : std_logic;
   signal secret_arr : std_logic_vector(3 downto 0);
   signal vp_rec     : my_rec_t;
   signal sub_y      : std_logic;
begin
   u_sub : entity work.prot_sub_ent port map (a => a, y => sub_y);
   secret_sig <= not a;
   secret_arr <= "1010";
   vp_rec     <= port_rec;
   y <= secret_arr(0) xor port_rec.field_a xor port_arr(0).field_a;
end architecture;
EOF

mk_1735 encrypt --key key.pem --lang vhdl --rights-file rights.txt \
   --in ip.vhd --out ip.vhdp
rm -f ip.vhd

cat > tb.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
use work.rec_pkg.all;
entity tb_vhpi is end entity;
architecture sim of tb_vhpi is
   signal a        : std_logic := '0';
   signal y        : std_logic;
   signal port_rec : my_rec_t := (field_a => '1', field_b => '0');
   signal port_arr : my_rec_arr_t := (others => (field_a => '0', field_b => '1'));
begin
   u_ip : entity work.prot_arr_ip
      port map (a => a, y => y, port_rec => port_rec, port_arr => port_arr);
   process begin wait for 1 ns; wait; end process;
end architecture;
EOF

cat > check.c <<'EOF'
#include "vhpi_user.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

static void on_start(const vhpiCbDataT *cb) {
   (void)cb;
   if (vhpi_handle_by_name(":tb_vhpi:u_ip", NULL) == NULL) {
      printf("FAIL: u_ip instance hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:a", NULL) == NULL) {
      printf("FAIL: port a hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:port_rec.field_a", NULL) == NULL) {
      printf("FAIL: port_rec.field_a hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:vp_rec.field_a", NULL) == NULL) {
      printf("FAIL: vp_rec.field_a hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:port_arr(0).field_a", NULL) == NULL) {
      printf("FAIL: port_arr(0).field_a hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:secret_sig", NULL) != NULL) {
      printf("FAIL: secret_sig visible\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:secret_arr", NULL) != NULL) {
      printf("FAIL: secret_arr visible\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:secret_arr(0)", NULL) != NULL) {
      printf("FAIL: secret_arr(0) visible\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:secret_arr(3)", NULL) != NULL) {
      printf("FAIL: secret_arr(3) visible\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:u_sub", NULL) != NULL) {
      printf("FAIL: u_sub child region visible\n"); exit(1);
   }
   vhpiHandleT uip = vhpi_handle_by_name(":tb_vhpi:u_ip", NULL);
   if (vhpi_handle_by_index(vhpiInternalRegions, uip, 0) != NULL) {
      printf("FAIL: u_sub visible via vhpi_handle_by_index\n"); exit(1);
   }
   vhpiHandleT rit = vhpi_iterator(vhpiInternalRegions, uip);
   if (rit != NULL && vhpi_scan(rit) != NULL) {
      printf("FAIL: u_sub visible via vhpi_scan\n"); exit(1);
   }
   for (int i = 0; i < 16; i++) {
      vhpiHandleT d = vhpi_handle_by_index(vhpiSigDecls, uip, i);
      if (d == NULL) continue;
      const char *dn = (const char *)vhpi_get_str(vhpiNameP, d);
      if (dn != NULL && (strcasecmp(dn, "secret_sig") == 0
                         || strcasecmp(dn, "secret_arr") == 0
                         || strcasecmp(dn, "sub_y") == 0)) {
         printf("FAIL: secret decl %s visible via vhpi_handle_by_index\n", dn);
         exit(1);
      }
   }
   vhpiHandleT dit = vhpi_iterator(vhpiSigDecls, uip);
   if (dit != NULL) {
      vhpiHandleT d;
      while ((d = vhpi_scan(dit)) != NULL) {
         const char *dn = (const char *)vhpi_get_str(vhpiNameP, d);
         if (dn != NULL && (strcasecmp(dn, "secret_sig") == 0
                            || strcasecmp(dn, "secret_arr") == 0
                            || strcasecmp(dn, "sub_y") == 0)) {
            printf("FAIL: secret decl %s visible via vhpi_scan\n", dn);
            exit(1);
         }
      }
   }
   printf("VHPI_ARR_PROTECT_OK\n");
}

static void startup(void) {
   vhpiCbDataT cb = { .reason = vhpiCbStartOfSimulation, .cb_rtn = on_start };
   vhpi_register_cb(&cb, 0);
}

void (*vhpi_startup_routines[])(void) = { startup, NULL };
EOF

INCDIR=$TESTDIR/../src/vhpi
if [ ! -f "$INCDIR/vhpi_user.h" ]; then
   INCDIR=$(dirname "$(which nvc)")/../include
fi
gcc -shared -fPIC -I"$INCDIR" check.c -o check.so

nvc --std=2008 --load=./check.so --protect-key=key.pem -a ip.vhdp tb.vhd -e tb_vhpi -r > out.txt 2>&1
grep -q "VHPI_ARR_PROTECT_OK" out.txt
