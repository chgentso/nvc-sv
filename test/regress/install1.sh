set -x

# nvc --install osvvm: clear messages when git or tclsh are missing and
# the Tcllib shipped in a binary package is put on TCLLIBPATH.

ROOT=$PWD/pkg
mkdir -p $ROOT/libexec/nvc-sv $ROOT/share/nvc-sv/tcllib/fileutil $PWD/bin
cp $TESTDIR/../contrib/functions.sh $TESTDIR/../contrib/install-osvvm.sh \
   $ROOT/libexec/nvc-sv/

BASH=$(command -v bash)
for c in dirname basename mkdir; do ln -sf $(command -v $c) bin/$c; done

export HOME=$PWD/home
export CACHE=$PWD/cache
mkdir -p $HOME $CACHE

# No git
PATH=$PWD/bin $BASH $ROOT/libexec/nvc-sv/install-osvvm.sh > out1.txt 2>&1 && exit 1
grep -q 'missing git' out1.txt

# No tclsh
printf '#!/bin/sh\nmkdir -p "$6"/.git\n' > bin/git
chmod +x bin/git
PATH=$PWD/bin $BASH $ROOT/libexec/nvc-sv/install-osvvm.sh > out2.txt 2>&1 && exit 1
grep -q 'missing tclsh' out2.txt

# The bundled Tcllib is passed to tclsh
printf '#!/bin/sh\necho "TCLLIBPATH=$TCLLIBPATH"\n' > bin/tclsh
chmod +x bin/tclsh
PATH=$PWD/bin $BASH $ROOT/libexec/nvc-sv/install-osvvm.sh > out3.txt 2>&1
grep -q "TCLLIBPATH={$ROOT/share/nvc-sv/tcllib}" out3.txt
