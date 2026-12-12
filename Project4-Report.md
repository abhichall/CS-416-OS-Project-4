---
geometry: margin=0.7in
fontsize: 10pt
---

# CS 416 Project 4 — RU File System

**Authors and NetIDs** — Abhi Challa (sc2639)

## Implementation

RUFS stores file contents and metadata in a single 32 MiB disk image named `DISKFILE` in the working directory. On the first mount, it writes a superblock, initializes the inode and data block bitmaps, and creates the root inode. On later mounts, it opens the existing image and validates the superblock and root inode. It closes the image on unmount.

Allocation scans the appropriate bitmap for a free slot. Inode updates read the containing block, replace the inode in memory, and write the block back. Directories store name-to-inode mappings in data blocks, and path lookup follows those mappings from the root. Files use up to 16 direct pointers to 4 KiB blocks. Reads and writes divide each request at block boundaries. Partial writes preserve the surrounding bytes, and reads stop at the recorded file size.

## Benchmark results

| Benchmark executable | Result | Elapsed time | Data blocks allocated | Total blocks used |
|:--|:--|--:|--:|--:|
| `simple_test` | Passed | 0.01 s | 23 | 90 |
| `test_case` | Passed | 0.01 s | 23 | 90 |

Each benchmark ran on a separate freshly formatted, single-threaded FUSE mount on iLab. Elapsed wall-clock time was measured with `/usr/bin/time` and excludes setup and mounting. The data block count comes from the on-disk allocation bitmap after each run. The total includes 67 reserved metadata blocks: one superblock, two bitmap blocks, and 64 inode-table blocks. After remounting, the verification script compared all 65,536 bytes against the expected pattern and counted 100 subdirectories. It then overwrote seven bytes at offset 4,093 and wrote a separate file starting at offset 8,195. After a second remount, it checked the overwritten file and the zero-filled gap in the second file.

## Build and run

On a FUSE-enabled iLab host, run `make` in the directory containing the submitted Makefile. Mount from that directory with `./rufs -s <mountpoint>`, using an existing empty directory as the mountpoint. To reproduce the tests, set `TESTDIR` in each supplied benchmark source to that mountpoint and run `make` in the benchmark directory. Run each benchmark on a fresh image by launching RUFS from a separate working directory for each test.

## Difficulties and remaining limitations

Unaligned writes require preserving the bytes outside the write range. RUFS handles this by reading an existing block before changing part of it and by zero-initializing newly allocated blocks. The optional deletion handlers are stubs that report success without removing entries, so repeating the benchmark on the same disk image can encounter existing files and directories. Implementing deletion would require invalidating the directory entry and releasing the inode and its data blocks. Indirect pointers are also omitted, which limits a file to 64 KiB.

## Collaboration and references

- Rutgers CS 416 Project 4 handout and starter code. Used for the filesystem requirements, FUSE callback interfaces, block driver, and benchmark workloads.
- OpenAI ChatGPT (Codex). Used to review the implementation against the handout, implement file reads and writes, run and summarize verification tests, and draft this report.
