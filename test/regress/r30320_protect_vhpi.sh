set -xe

# R32-5: VHPI vhpi_handle_by_name indexed-name path must not return handles for
# hidden protected array elements, and child regions are hidden without
# PROT_R_CHILD_VISIBLE.

mk_1735 keygen key.pem 2048 || exit 0

cat > ip.vhd <<'EOF'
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
entity prot_arr_ip is
   port (a : in std_logic; y : out std_logic);
end entity;
architecture rtl of prot_arr_ip is
   signal secret_sig : std_logic;
   signal secret_arr : std_logic_vector(3 downto 0);
   signal sub_y      : std_logic;
begin
   u_sub : entity work.prot_sub_ent port map (a => a, y => sub_y);
   secret_sig <= not a;
   secret_arr <= "1010";
   y <= secret_arr(0);
end architecture;
EOF

mk_1735 encrypt --key key.pem --lang vhdl --in ip.vhd --out ip.vhdp
rm -f ip.vhd

cat > tb.vhd <<'EOF'
library ieee;
use ieee.std_logic_1164.all;
entity tb_vhpi is end entity;
architecture sim of tb_vhpi is
   signal a : std_logic := '0';
   signal y : std_logic;
begin
   u_ip : entity work.prot_arr_ip port map (a => a, y => y);
   process begin wait for 1 ns; wait; end process;
end architecture;
EOF

cat > check.c <<'EOF'
#include "vhpi_user.h"
#include <stdio.h>
#include <stdlib.h>

static void on_start(const vhpiCbDataT *cb) {
   (void)cb;
   if (vhpi_handle_by_name(":tb_vhpi:u_ip", NULL) == NULL) {
      printf("FAIL: u_ip instance hidden\n"); exit(1);
   }
   if (vhpi_handle_by_name(":tb_vhpi:u_ip:a", NULL) == NULL) {
      printf("FAIL: port a hidden\n"); exit(1);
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
