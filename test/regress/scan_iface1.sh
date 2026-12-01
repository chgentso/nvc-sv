set -xe

# --scan reports "ports":true for modules, interfaces, and programs whose
# only ports are interface ports, and "ports":false when portless

which nvc

nvc --scan $TESTDIR/scan/sv13.sv > scan.json

grep -q '"name":"WORK.IFACE_PORTS_ONLY","kind":"interface","ports":true' scan.json
grep -q '"name":"WORK.MOD_IFACE_ONLY","kind":"module","ports":true' scan.json
grep -q '"name":"WORK.PROG_IFACE_ONLY","kind":"program","ports":true' scan.json
grep -q '"name":"WORK.IFACE_NO_PORTS","kind":"interface","ports":false' scan.json
grep -q '"name":"WORK.MOD_NO_PORTS","kind":"module","ports":false' scan.json
