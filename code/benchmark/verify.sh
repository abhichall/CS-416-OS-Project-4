#!/bin/bash
set -eu
root=$(cd "$(dirname "$0")/../.." && pwd)
make -B -C "$root/code"
work=$(mktemp -d)
echo "$work"
for name in simple_test test_cases; do
  mkdir "$work/$name"
  cd "$work/$name"
  m=$PWD/mnt
  mkdir "$m"
  sed "s|/tmp/mountdir|$m|g" "$root/code/benchmark/$name.c" > bench.c
  gcc -g bench.c -o bench
  trap 'if mountpoint -q "$m"; then fusermount -u "$m"; fi' EXIT
  mount_rufs() {
    "$root/code/rufs" -s "$m"
    findmnt -n -M "$m" -o SOURCE,FSTYPE | grep fuse.rufs
  }
  mount_rufs
  /usr/bin/time -f '%e s' ./bench
  fusermount -u "$m"
  python3 - <<'PY'
import struct
with open("DISKFILE", "rb") as image:
    _, bitmap, _, reserved = struct.unpack_from("=IIII", image.read(24), 8)
    image.seek(bitmap * 4096)
    used = sum(bin(x).count("1") for x in image.read(4096))
    print(f"{used} data blocks, {reserved + used} total blocks")
PY
  mount_rufs
  python3 - <<'PY'
from pathlib import Path
p=Path("mnt/file")
data=b''.join(bytes([97+i])*4096 for i in range(16))
assert p.read_bytes()==data
assert len(list(Path("mnt/files").iterdir()))==100
with p.open("r+b",buffering=0) as f:
 f.seek(4093)
 assert f.write(b"ABCDEFG")==7
assert p.read_bytes()==data[:4093]+b"ABCDEFG"+data[4100:]
with open("mnt/sparse","wb") as f:
 f.seek(8195)
 f.write(b"test")
PY
  fusermount -u "$m"
  mount_rufs
  python3 - <<'PY'
from pathlib import Path
assert Path("mnt/sparse").read_bytes()==bytes(8195)+b"test"
data=b''.join(bytes([97+i])*4096 for i in range(16))
assert Path("mnt/file").read_bytes()==data[:4093]+b"ABCDEFG"+data[4100:]
print("persistence OK")
PY
  fusermount -u "$m"
  trap - EXIT
  rm DISKFILE bench bench.c
  rmdir mnt
done
cd "$root"
rmdir "$work/simple_test" "$work/test_cases" "$work"
