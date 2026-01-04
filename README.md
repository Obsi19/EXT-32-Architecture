# EXT2 File System Reader (Lab 13)

A clean and structured implementation of a **read-only EXT2 filesystem parser** that works directly on a raw disk image. The project implements minimal filesystem utilities without mounting the image or relying on kernel filesystem drivers.

---

## Table of Contents

1. [Project Overview](#project-overview)
2. [Features](#features)
3. [Build Instructions](#build-instructions)
4. [Usage](#usage)
5. [Internal Design & EXT2 Parsing](#internal-design--ext2-parsing)
   - [Superblock](#1-superblock)
   - [Block Group Descriptor Table](#2-block-group-descriptor-table)
   - [Inode Table](#3-inode-table)
   - [Directory Entries](#4-directory-entries)
   - [Inode Offset Calculation](#5-inode-offset-calculation)
6. [Supported EXT2 Features](#supported-ext2-features)
7. [Limitations](#limitations)
8. [Reference Tables](#reference-tables)
9. [Sample Output](#sample-output)
10. [Project Files](#project-files)
11. [Testing & Verification](#testing--verification)
12. [Author](#author)

---

## Project Overview

This program reads an **EXT2 filesystem image directly from raw bytes** and implements two basic filesystem utilities:

- `` – Lists files and directories in the root directory
- `` – Copies a file from the EXT2 image to the host system

> ⚠️ The filesystem image is **not mounted**. All metadata and file contents are parsed manually using low-level I/O (`open`, `pread`, `write`).

---

## Features

- Direct EXT2 filesystem parsing
- Root directory traversal
- File copying with large-file support
- Full support for direct and indirect block addressing
- Clear error handling and validation

---

## Build Instructions

Compile using **C++17**:

```bash
g++ -O2 -Wall -Wextra -std=c++17 ext_fs.cpp -o myfs
```

---

## Usage

### List Files in Root Directory

```bash
./myfs my_partition.img ls
```

### Copy a File from the Image

```bash
./myfs my_partition.img cp <filename>
```

The file is copied into the **current working directory** with the same name.

---

## Internal Design & EXT2 Parsing

### 1. Superblock

Located at **offset 1024 bytes**, the superblock contains essential filesystem metadata:

- `s_magic (0xEF53)` – EXT2 signature validation
- `s_log_block_size` – Determines block size
- `s_inodes_count`, `s_blocks_count`
- `s_inodes_per_group`, `s_blocks_per_group`
- `s_rev_level` – Revision level
- `s_inode_size` – Inode size (revision ≥ 1)

**Block size calculation:**

```
block_size = 1024 << s_log_block_size
```

---

### 2. Block Group Descriptor Table

Location depends on block size:

- **Block 2** for 1024-byte blocks
- **Block 1** for larger blocks

Each descriptor provides:

- `bg_inode_table` – Starting block of inode table
- `bg_block_bitmap` – Block allocation bitmap
- `bg_inode_bitmap` – Inode allocation bitmap

---

### 3. Inode Table

Each inode stores file metadata and data block pointers:

- `i_mode` – File type and permissions
- `i_size` – Lower 32 bits of file size
- `i_dir_acl` – Upper 32 bits of size (for large files)
- `i_block[15]` – Block pointers

**Block pointer layout:**

- `0–11` → Direct blocks
- `12` → Single indirect block
- `13` → Double indirect block
- `14` → Triple indirect block

---

### 4. Directory Entries

Directories are stored as **variable-length linked entries**:

- `inode` – Inode number
- `rec_len` – Entry size (used for traversal)
- `name_len` – Filename length
- `file_type` – Entry type
- `name` – Filename (not null-terminated)

---

### 5. Inode Offset Calculation

```text
index        = inode_number - 1
block_group  = index / inodes_per_group
local_index  = index % inodes_per_group
offset       = bg_inode_table * block_size
               + local_index * inode_size
```

---

## Supported EXT2 Features

| Feature                   | Status |
| ------------------------- | ------ |
| Superblock parsing        | ✅      |
| Block group descriptors   | ✅      |
| Inode reading             | ✅      |
| Root directory listing    | ✅      |
| File copying              | ✅      |
| Direct blocks             | ✅      |
| Single indirect blocks    | ✅      |
| Double indirect blocks    | ✅      |
| Triple indirect blocks    | ✅      |
| File type display         | ✅      |
| File size display         | ✅      |
| Large file support (>4GB) | ✅      |
| Robust error handling     | ✅      |

---

## Limitations

1. **Root directory only** – No path traversal support
2. **Read-only** – Cannot modify the filesystem image
3. **No symlink resolution** – Symbolic links are detected but not followed
4. **No extended attributes** – ACLs and xattrs are ignored
5. **Sparse files** – Holes are copied as zero-filled data
6. **No EXT3/EXT4 journal support**

---

## Reference Tables

### EXT2 `i_mode` File Types

| Value  | Type             |
| ------ | ---------------- |
| 0xC000 | Socket           |
| 0xA000 | Symbolic Link    |
| 0x8000 | Regular File     |
| 0x6000 | Block Device     |
| 0x4000 | Directory        |
| 0x2000 | Character Device |
| 0x1000 | FIFO             |

### Directory Entry `file_type` Values

| Value | Type             |
| ----- | ---------------- |
| 0     | Unknown          |
| 1     | Regular File     |
| 2     | Directory        |
| 3     | Character Device |
| 4     | Block Device     |
| 5     | FIFO             |
| 6     | Socket           |
| 7     | Symbolic Link    |

---

## Sample Output

![alt text](image-1.png)

### `ls` Command

```text
=== EXT2 Filesystem Info ===
Block size:       4096 bytes
Inode size:       256 bytes
Total blocks:     51200
Total inodes:     51200
Block groups:     2
Inodes per group: 25600
============================

Contents of root directory (inode 2):
--------------------------------------------------
TYPE    INODE     SIZE        NAME
--------------------------------------------------
DIR     2         4096        .
DIR     2         4096        ..
DIR     11        16384       lost+found
FILE    12        41          hello.txt
FILE    13        86          test.txt
DIR     25601     4096        mydir
--------------------------------------------------
Total entries: 6
```

### `cp` Command

![alt text](image-2.png)

```text
Copying 'hello.txt' (41 bytes)...
Successfully copied 41 bytes to 'hello.txt'
```

---

## Project Files

- `ext_fs.cpp` – Main source code
- `README.md` – Project documentation
- `my_partition.img` – EXT2 disk image (200MB)
- `myfs` – Compiled executable

---

## Testing & Verification

The program was validated using:

1. Small text files (<1 KB)
2. Medium binary files (\~100 KB)
3. Files spanning multiple blocks
4. Error cases (missing files, directory inputs)

MD5 checksums of copied files matched the originals.

---

## Author

**Wahaj Aziz**\
**Bscs23107**\
**For Lab 13 – Operating Systems Course**

