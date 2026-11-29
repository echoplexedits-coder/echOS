# EchOS — shared tool environment.
#
# Sourced by the build and test scripts. Puts the optional local toolchain
# prefix (see scripts/bootstrap-toolchain.sh) ahead of the system paths so an
# unprivileged prefix works without sudo.
#
# Override the location with:  ECHOS_TOOLS=/path/to/prefix make iso

: "${ECHOS_TOOLS:=$HOME/.echos-tools}"
export ECHOS_TOOLS
export PATH="$ECHOS_TOOLS/usr/bin:$ECHOS_TOOLS/bin:$PATH"
export LD_LIBRARY_PATH="$ECHOS_TOOLS/usr/lib/x86_64-linux-gnu:$ECHOS_TOOLS/lib/x86_64-linux-gnu${LD_LIBRARY_PATH:+:$LD_LIBRARY_PATH}"

# QEMU loads its accelerator/device modules from a compiled-in path; point it
# at the private prefix when one is in use.
if [ -d "$ECHOS_TOOLS/usr/lib/x86_64-linux-gnu/qemu" ]; then
    export QEMU_MODULE_DIR="$ECHOS_TOOLS/usr/lib/x86_64-linux-gnu/qemu"
fi
