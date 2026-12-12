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

Run `bash code/benchmark/verify.sh` from the repository root on Linux with FUSE 2, Python 3, findmnt and GNU time installed. The script builds temporary copies of the supplied benchmarks with distinct mount paths, checks each mount type, and runs each benchmark on its own fresh image. It verifies byte contents, directory entries, partial overwrites and sparse writes across remounts.

To unmount the manual example above, run `fusermount -u /tmp/mountdir`. The image remains available for the next run. Deletion and truncation are stubs, so use a fresh image for each benchmark.

See the [project specification](Project4.pdf) and [implementation report](Project4-Report.md) for design details and recorded results.
