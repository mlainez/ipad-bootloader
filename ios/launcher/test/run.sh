#!/usr/bin/env bash
# The boot helper's ext4 reader (ios/launcher/ext4.c) against images the host's
# mke2fs makes: the files read back byte for byte, an extent tree of depth
# 1, an indexed directory, and a journal needing recovery refused.
set -euo pipefail
here=$(cd "$(dirname "$0")" && pwd)
t=$(mktemp -d)
trap 'rm -rf "$t"' EXIT
cc -O2 -Wall -Wextra -Werror -o "$t/ext4-cat" "$here/ext4-cat.c"
mkdir -p "$t/root/boot" "$t/root/many"
head -c 6000000 /dev/urandom > "$t/root/boot/payload.bin"
# 10 data runs between holes: more extents than the inode holds (depth 1)
for i in $(seq 0 9); do
	head -c 8192 /dev/urandom | dd of="$t/root/sparse" bs=4096 seek=$((i * 300)) conv=notrunc status=none
done
for i in $(seq 1 3000); do : > "$t/root/many/file-$i"; done
echo "the last one" > "$t/root/many/file-3000"
mke2fs -q -F -t ext4 -b 4096 -L test -d "$t/root" "$t/img" 64M
e2fsck -fyD "$t/img" > /dev/null 2>&1 || [ $? -le 1 ]   # indexes the directories
check() {
	"$t/ext4-cat" "$t/img" "$1" > "$t/out"
	cmp "$t/out" "$t/root$1"
	echo "ok: $1"
}
[ "$("$t/ext4-cat" "$t/img" --label)" = test ] && echo "ok: the volume label reads"
head -c 1048576 /dev/zero > "$t/zero"
[ "$("$t/ext4-cat" "$t/zero" --label)" = "not ext" ] && echo "ok: a partition without ext is told apart"
check /boot/payload.bin
check /sparse
check /many/file-3000
debugfs -R "stat /sparse" "$t/img" 2>/dev/null | grep -q "(ETB0)"
echo "ok: /sparse has an extent tree block"
debugfs -R "htree /many" "$t/img" 2>/dev/null | grep -q "Root node"
echo "ok: /many is indexed"
! "$t/ext4-cat" "$t/img" /boot/missing 2>/dev/null && echo "ok: a missing file is refused"
# needs_recovery set, as a crash leaves it
debugfs -w -R "feature needs_recovery" "$t/img" > /dev/null 2>&1
! "$t/ext4-cat" "$t/img" /boot/payload.bin 2> "$t/err" && grep -q recovery "$t/err" &&
	echo "ok: a journal needing recovery is refused"
echo "ext4 reader: all tests passed"
