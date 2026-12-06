# SPDX-License-Identifier: GPL-2.0-only
# Sourced by scripts/build-ios: the iPad 1's loader and boot code, into $out, and the
# helper's asset list, "$b/assets.h". The names it builds go into built.

# k48ap-hold reads the kernel through task_for_pid 0
"${cc[@]}" -Wno-int-to-pointer-cast -Wno-pointer-to-int-cast -c "$d/hold/k48ap-hold.c" -o "$b/k48ap-hold.o"
link -pie -e start "$b/start.o" "$b/k48ap-hold.o" "$b/libSystem.dylib" "$b/IOKit.dylib" "$b/CoreFoundation.dylib" \
    -o "$out/k48ap-hold"
ldid -S"$d/hold/entitlements.plist" "$out/k48ap-hold"

# The wake stub (position independent, its page table appended at offset 256 at run time) and
# the hooks bootchain/derive.py puts into Apple's iBSS and iBEC.
bare stub "$d/hold/stub.S" 0
[ "$(stat -c%s "$out/stub.bin")" = 256 ] || { echo "the stub is not 256 bytes" >&2; exit 1; }
bare ibss-chain "$d/bootchain/ibss-chain.S" 0x840008f0 -Wl,--defsym=ibss_target=0x41000000
bare ibec-autoboot "$d/bootchain/ibec-autoboot.S" 0x5ff00eb4
# The trampoline every payload starts with (scripts/make-payload): exactly 4 KiB at 0x40000000.
bare trampoline "$d/trampoline.S" 0x40000000 -march=armv7-a -mfpu=vfpv3 -marm
[ "$(stat -c%s "$out/trampoline.bin")" = 4096 ] || { echo "the trampoline is not 4096 bytes" >&2; exit 1; }
built+=(k48ap-hold stub.bin ibss-chain.bin ibec-autoboot.bin trampoline.bin)

# The helper checks Apple's patched loaders (bootchain/expected.txt), k48ap-hold and the stub;
# the payload is the user's build and is checked for its form.
{
    grep -v '^#' "$d/bootchain/expected.txt"
    asset_line /usr/local/ipad-bootloader/k48ap-hold "$out/k48ap-hold"
    asset_line /usr/local/ipad-bootloader/stub.bin "$out/stub.bin"
} | assets_h > "$b/assets.h"
