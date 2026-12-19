set -xe

# IEEE 1735 VHPI visibility: ports + viewport visible, internals hidden

mk_1735 keygen key.pem 2048 || exit 0

cat > rights.txt <<'EOF'
begin_commonblock
control decryption = (activity == "simulation")
viewport = (object = "vp_sig", access = "read")
end_commonblock
EOF

cat > ip.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity prot_vhpi_ip is
   port (
      a : in  std_logic;
      y : out std_logic
   );
end entity;

architecture rtl of prot_vhpi_ip is
   signal secret_vhpi_sig : std_logic;
   signal vp_sig          : std_logic;
begin
   secret_vhpi_sig <= not a;
   vp_sig <= a;
   y <= secret_vhpi_sig;
end architecture;
EOF

mk_1735 encrypt --key key.pem --lang vhdl --rights-file rights.txt \
   --in ip.vhd --out ip.vhdp
rm -f ip.vhd

cat > tb.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;

entity tb_vhpi is end entity;

architecture sim of tb_vhpi is
   signal a : std_logic := '0';
   signal y : std_logic;
begin
   u_ip : entity work.prot_vhpi_ip port map (a => a, y => y);
   process begin
      wait for 1 ns;
      wait;
   end process;
end architecture;
EOF

cat > check_vhpi.c <<'EOF'
#include "vhpi_user.h"
#include <stdio.h>
#include <stdlib.h>

static void on_start(const vhpiCbDataT *cb) {
   (void)cb;
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:secret_vhpi_sig", NULL) != NULL) {
      printf("FAIL: secret_vhpi_sig visible\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:a", NULL) == NULL) {
      printf("FAIL: port a hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:vp_sig", NULL) == NULL) {
      printf("FAIL: viewport vp_sig hidden\n"); exit(1);
   }
   printf("VHPI_PROTECT_OK\n");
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
gcc -shared -fPIC -I"$INCDIR" check_vhpi.c -o check_vhpi.so

nvc --std=08 --load=./check_vhpi.so --protect-key=key.pem -a ip.vhdp tb.vhd -e tb_vhpi -r > vhpi_out.txt 2>&1
grep -q "VHPI_PROTECT_OK" vhpi_out.txt
