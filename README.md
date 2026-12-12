# RU File System (RUFS)

CS 416 Project 4 implements a userspace file system in C using FUSE. RUFS stores files, directories, and allocation metadata in a 32 MiB image named `DISKFILE` in the directory where you launch it.

## Build and mount

On Linux, install GCC, Make, FUSE 2 and its development headers. Run these commands from the repository root with access to `/dev/fuse`.

```sh
make -C code
make -C code/benchmark
mkdir /tmp/mountdir
./code/rufs -s /tmp/mountdir
```

## Run the benchmarks

Both benchmarks use `/tmp/mountdir`. Confirm that RUFS is mounted there before running them.

```sh
mountpoint -q /tmp/mountdir && ./code/benchmark/simple_test
mountpoint -q /tmp/mountdir && ./code/benchmark/test_case
fusermount -u /tmp/mountdir
```

Unmounting preserves the image for the next run. To use a different mount point, update `TESTDIR` in both benchmark sources and rebuild with `make -B -C code/benchmark`.

See the [project specification](Project4.pdf) and [implementation report](Project4-Report.md) for design details and recorded results.
