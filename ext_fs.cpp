/*
 * myfs.cpp - EXT2 File System Image Reader
 * 
 * This program reads an EXT2 file system image directly (raw bytes) and implements:
 *   - ls: List files and directories in the root directory
 *   - cp: Copy a file from the image to the host system
 *
 * Build:
 *   g++ -O2 -Wall -Wextra -std=c++17 ext_fs.cpp -o myfs
 *
 * Usage:
 *   ./myfs my_partition.img ls
 *   ./myfs my_partition.img cp <filename>
 *
 * References:
 *   - EXT2 Documentation: https://www.nongnu.org/ext2-doc/ext2.html
 *
 * Notes:
 *   - Uses low-level I/O only (open, pread, write). No mounting, no system() calls.
 *   - Root inode is always inode #2 in EXT2.
 *   - Supports direct blocks, single/double/triple indirect blocks for large files.
 */

#include <cstdint>
#include <cstring>
#include <cerrno>
#include <cstdlib>
#include <iostream>
#include <iomanip>
#include <string>
#include <vector>
#include <functional>

#include <fcntl.h>
#include <unistd.h>
#include <sys/stat.h>
#include <sys/types.h>

// ===========================================================================
// EXT2 On-Disk Structures (packed to match exact disk layout)
// ===========================================================================

#pragma pack(push, 1)

/*
 * Superblock - Located at byte offset 1024 from the start of the volume.
 * Contains essential file system parameters.
 * Reference: https://www.nongnu.org/ext2-doc/ext2.html#superblock
 */
struct Ext2Superblock {
    uint32_t s_inodes_count;        // Total number of inodes
    uint32_t s_blocks_count;        // Total number of blocks
    uint32_t s_r_blocks_count;      // Reserved blocks for superuser
    uint32_t s_free_blocks_count;   // Free blocks counter
    uint32_t s_free_inodes_count;   // Free inodes counter
    uint32_t s_first_data_block;    // First data block (0 or 1)
    uint32_t s_log_block_size;      // Block size = 1024 << s_log_block_size
    int32_t  s_log_frag_size;       // Fragment size (obsolete)
    uint32_t s_blocks_per_group;    // Blocks per block group
    uint32_t s_frags_per_group;     // Fragments per group (obsolete)
    uint32_t s_inodes_per_group;    // Inodes per block group
    uint32_t s_mtime;               // Last mount time
    uint32_t s_wtime;               // Last write time
    uint16_t s_mnt_count;           // Mount count since last fsck
    uint16_t s_max_mnt_count;       // Max mounts before fsck
    uint16_t s_magic;               // Magic signature (0xEF53)
    uint16_t s_state;               // File system state
    uint16_t s_errors;              // Error handling behavior
    uint16_t s_minor_rev_level;     // Minor revision level
    uint32_t s_lastcheck;           // Last fsck time
    uint32_t s_checkinterval;       // Max time between fscks
    uint32_t s_creator_os;          // Creator OS
    uint32_t s_rev_level;           // Revision level (0=original, 1=dynamic)
    uint16_t s_def_resuid;          // Default UID for reserved blocks
    uint16_t s_def_resgid;          // Default GID for reserved blocks
    
    // EXT2_DYNAMIC_REV (rev >= 1) specific fields
    uint32_t s_first_ino;           // First non-reserved inode
    uint16_t s_inode_size;          // Inode structure size
    uint16_t s_block_group_nr;      // Block group of this superblock
    uint32_t s_feature_compat;      // Compatible feature flags
    uint32_t s_feature_incompat;    // Incompatible feature flags
    uint32_t s_feature_ro_compat;   // Read-only compatible features
    uint8_t  s_uuid[16];            // Volume UUID
    char     s_volume_name[16];     // Volume name
    char     s_last_mounted[64];    // Last mount path
    uint32_t s_algo_bitmap;         // Compression algorithm bitmap
    
    // Performance hints
    uint8_t  s_prealloc_blocks;     // Blocks to preallocate for files
    uint8_t  s_prealloc_dir_blocks; // Blocks to preallocate for dirs
    uint16_t s_padding1;            // Alignment padding
    
    // Journaling support (EXT3)
    uint8_t  s_journal_uuid[16];    // Journal UUID
    uint32_t s_journal_inum;        // Journal inode number
    uint32_t s_journal_dev;         // Journal device number
    uint32_t s_last_orphan;         // Head of orphan inode list
    
    // Directory indexing
    uint32_t s_hash_seed[4];        // Hash seed for directory indexing
    uint8_t  s_def_hash_version;    // Default hash algorithm
    uint8_t  s_reserved_char_pad;   // Padding
    uint16_t s_reserved_word_pad;   // Padding
    
    // Other options
    uint32_t s_default_mount_opts;  // Default mount options
    uint32_t s_first_meta_bg;       // First meta block group
    
    uint8_t  s_reserved[760];       // Padding to 1024 bytes
};

/*
 * Block Group Descriptor - Describes a block group's metadata locations.
 * The Block Group Descriptor Table starts at the block after the superblock.
 * Reference: https://www.nongnu.org/ext2-doc/ext2.html#block-group-descriptor-table
 */
struct Ext2GroupDesc {
    uint32_t bg_block_bitmap;       // Block containing block bitmap
    uint32_t bg_inode_bitmap;       // Block containing inode bitmap
    uint32_t bg_inode_table;        // First block of inode table
    uint16_t bg_free_blocks_count;  // Free blocks in this group
    uint16_t bg_free_inodes_count;  // Free inodes in this group
    uint16_t bg_used_dirs_count;    // Directories in this group
    uint16_t bg_pad;                // Padding
    uint8_t  bg_reserved[12];       // Reserved for future use
};

/*
 * Inode Structure - Contains metadata about a file/directory.
 * Reference: https://www.nongnu.org/ext2-doc/ext2.html#inode-table
 * 
 * i_block[0-11]:  Direct block pointers
 * i_block[12]:    Single indirect block pointer
 * i_block[13]:    Double indirect block pointer  
 * i_block[14]:    Triple indirect block pointer
 */
struct Ext2Inode {
    uint16_t i_mode;          // File mode (type + permissions)
    uint16_t i_uid;           // Owner UID (lower 16 bits)
    uint32_t i_size;          // File size in bytes (lower 32 bits)
    uint32_t i_atime;         // Last access time
    uint32_t i_ctime;         // Creation time
    uint32_t i_mtime;         // Last modification time
    uint32_t i_dtime;         // Deletion time
    uint16_t i_gid;           // Group ID (lower 16 bits)
    uint16_t i_links_count;   // Hard links count
    uint32_t i_blocks;        // Blocks count (in 512-byte sectors)
    uint32_t i_flags;         // File flags
    uint32_t i_osd1;          // OS-dependent value 1
    uint32_t i_block[15];     // Block pointers (12 direct + 3 indirect)
    uint32_t i_generation;    // File version (for NFS)
    uint32_t i_file_acl;      // File ACL (extended attributes)
    uint32_t i_dir_acl;       // Directory ACL / upper 32 bits of file size
    uint32_t i_faddr;         // Fragment address (obsolete)
    uint8_t  i_osd2[12];      // OS-dependent value 2
};

/*
 * Directory Entry Structure - Variable length entry in directory data blocks.
 * Reference: https://www.nongnu.org/ext2-doc/ext2.html#linked-directory-entry-structure
 */
struct Ext2DirEntry {
    uint32_t inode;       // Inode number (0 = deleted entry)
    uint16_t rec_len;     // Total entry length (to next entry)
    uint8_t  name_len;    // Name length (actual characters)
    uint8_t  file_type;   // File type indicator
    // char name[name_len] follows (NOT null-terminated on disk)
};

#pragma pack(pop)

// ===========================================================================
// EXT2 Constants
// ===========================================================================

static constexpr uint16_t EXT2_SUPER_MAGIC  = 0xEF53;  // Superblock magic number
static constexpr uint32_t EXT2_ROOT_INO     = 2;       // Root directory inode
static constexpr off_t    SUPERBLOCK_OFFSET = 1024;    // Superblock byte offset

// File type values (from i_mode field, upper 4 bits)
static constexpr uint16_t EXT2_S_IFSOCK = 0xC000;  // Socket
static constexpr uint16_t EXT2_S_IFLNK  = 0xA000;  // Symbolic link
static constexpr uint16_t EXT2_S_IFREG  = 0x8000;  // Regular file
static constexpr uint16_t EXT2_S_IFBLK  = 0x6000;  // Block device
static constexpr uint16_t EXT2_S_IFDIR  = 0x4000;  // Directory
static constexpr uint16_t EXT2_S_IFCHR  = 0x2000;  // Character device
static constexpr uint16_t EXT2_S_IFIFO  = 0x1000;  // FIFO (named pipe)
static constexpr uint16_t EXT2_S_IFMT   = 0xF000;  // File type mask

// Directory entry file_type values (used when filetype feature is enabled)
static constexpr uint8_t EXT2_FT_UNKNOWN  = 0;
static constexpr uint8_t EXT2_FT_REG_FILE = 1;
static constexpr uint8_t EXT2_FT_DIR      = 2;
static constexpr uint8_t EXT2_FT_CHRDEV   = 3;
static constexpr uint8_t EXT2_FT_BLKDEV   = 4;
static constexpr uint8_t EXT2_FT_FIFO     = 5;
static constexpr uint8_t EXT2_FT_SOCK     = 6;
static constexpr uint8_t EXT2_FT_SYMLINK  = 7;

// ===========================================================================
// Utility Functions
// ===========================================================================

// Print error message with errno and exit
static void die(const std::string& msg) {
    std::cerr << "Error: " << msg << ": " << strerror(errno) << "\n";
    std::exit(1);
}

// Print error message and exit
static void die_msg(const std::string& msg) {
    std::cerr << "Error: " << msg << "\n";
    std::exit(1);
}

// Safe pread wrapper - reads exactly n bytes or exits
static void xpread(int fd, void* buf, size_t n, off_t off) {
    ssize_t total = 0;
    while (static_cast<size_t>(total) < n) {
        ssize_t r = ::pread(fd, static_cast<char*>(buf) + total, n - total, off + total);
        if (r < 0) {
            if (errno == EINTR) continue;
            die("pread");
        }
        if (r == 0) {
            std::cerr << "Error: Unexpected EOF at offset " << (off + total) 
                      << ", wanted " << n << " bytes, got " << total << "\n";
            std::exit(1);
        }
        total += r;
    }
}

// Ceiling division for unsigned integers
static inline uint32_t ceil_div(uint32_t a, uint32_t b) {
    return (a + b - 1) / b;
}

// ===========================================================================
// File System Context
// ===========================================================================

struct Fs {
    int fd{-1};                 // File descriptor for the image
    Ext2Superblock sb{};        // Cached superblock
    uint32_t block_size{0};     // Block size in bytes
    uint32_t inode_size{0};     // Inode structure size
    uint32_t groups_count{0};   // Number of block groups
    uint32_t ptrs_per_block{0}; // Block pointers per indirect block
    off_t gdtable_off{0};       // Byte offset of group descriptor table
};

// Calculate block size from superblock
static inline uint32_t calc_block_size(const Ext2Superblock& sb) {
    return 1024u << sb.s_log_block_size;
}

// Open and validate an EXT2 image
static void fs_open(Fs& fs, const std::string& path) {
    fs.fd = ::open(path.c_str(), O_RDONLY);
    if (fs.fd < 0) die("Cannot open image file '" + path + "'");
    
    // Read superblock at offset 1024
    xpread(fs.fd, &fs.sb, sizeof(fs.sb), SUPERBLOCK_OFFSET);
    
    // Validate magic number
    if (fs.sb.s_magic != EXT2_SUPER_MAGIC) {
        die_msg("Not an EXT2 filesystem (invalid magic: 0x" + 
                std::to_string(fs.sb.s_magic) + ", expected 0xEF53)");
    }
    
    // Calculate block size
    fs.block_size = calc_block_size(fs.sb);
    if (fs.block_size < 1024 || fs.block_size > 65536) {
        die_msg("Invalid block size: " + std::to_string(fs.block_size));
    }
    
    // Determine inode size
    // Rev 0: always 128 bytes
    // Rev 1+: use s_inode_size (default 128 if not set)
    if (fs.sb.s_rev_level == 0) {
        fs.inode_size = 128;
    } else {
        fs.inode_size = fs.sb.s_inode_size ? fs.sb.s_inode_size : 128;
    }
    
    // Calculate number of block groups
    fs.groups_count = ceil_div(fs.sb.s_blocks_count, fs.sb.s_blocks_per_group);
    
    // Calculate pointers per indirect block (each pointer is 4 bytes)
    fs.ptrs_per_block = fs.block_size / sizeof(uint32_t);
    
    // Locate group descriptor table
    // For 1024-byte blocks: superblock is in block 1, GDT starts at block 2
    // For larger blocks: superblock is in block 0, GDT starts at block 1
    uint32_t gd_block = (fs.block_size == 1024) ? 2 : 1;
    fs.gdtable_off = static_cast<off_t>(gd_block) * fs.block_size;
    
    // Print filesystem info
    std::cout << "=== EXT2 Filesystem Info ===\n";
    std::cout << "Block size:       " << fs.block_size << " bytes\n";
    std::cout << "Inode size:       " << fs.inode_size << " bytes\n";
    std::cout << "Total blocks:     " << fs.sb.s_blocks_count << "\n";
    std::cout << "Total inodes:     " << fs.sb.s_inodes_count << "\n";
    std::cout << "Block groups:     " << fs.groups_count << "\n";
    std::cout << "Inodes per group: " << fs.sb.s_inodes_per_group << "\n";
    std::cout << "============================\n\n";
}

// Close the file system
static void fs_close(Fs& fs) {
    if (fs.fd >= 0) {
        ::close(fs.fd);
        fs.fd = -1;
    }
}

// ===========================================================================
// Block and Inode I/O
// ===========================================================================

// Read a block group descriptor
static Ext2GroupDesc read_group_desc(const Fs& fs, uint32_t group_num) {
    if (group_num >= fs.groups_count) {
        die_msg("Invalid block group number: " + std::to_string(group_num));
    }
    
    Ext2GroupDesc gd{};
    off_t off = fs.gdtable_off + static_cast<off_t>(group_num) * sizeof(Ext2GroupDesc);
    xpread(fs.fd, &gd, sizeof(gd), off);
    return gd;
}

// Read an inode by number (1-based)
static Ext2Inode read_inode(const Fs& fs, uint32_t inode_num) {
    if (inode_num == 0 || inode_num > fs.sb.s_inodes_count) {
        die_msg("Invalid inode number: " + std::to_string(inode_num));
    }
    
    // Inodes are 1-based, convert to 0-based index
    uint32_t idx = inode_num - 1;
    uint32_t group = idx / fs.sb.s_inodes_per_group;
    uint32_t index = idx % fs.sb.s_inodes_per_group;
    
    // Get the group descriptor to find the inode table location
    Ext2GroupDesc gd = read_group_desc(fs, group);
    
    // Calculate byte offset of the inode
    off_t table_off = static_cast<off_t>(gd.bg_inode_table) * fs.block_size;
    off_t inode_off = table_off + static_cast<off_t>(index) * fs.inode_size;
    
    Ext2Inode ino{};
    xpread(fs.fd, &ino, sizeof(ino), inode_off);
    return ino;
}

// Read a data block into buffer
static void read_block(const Fs& fs, uint32_t block_num, void* buf) {
    if (block_num == 0) {
        // Block 0 means "hole" - fill with zeros
        memset(buf, 0, fs.block_size);
        return;
    }
    
    if (block_num >= fs.sb.s_blocks_count) {
        die_msg("Invalid block number: " + std::to_string(block_num));
    }
    
    off_t off = static_cast<off_t>(block_num) * fs.block_size;
    xpread(fs.fd, buf, fs.block_size, off);
}

// Get file size from inode (handles large files for rev >= 1)
static uint64_t inode_file_size(const Fs& fs, const Ext2Inode& ino) {
    uint64_t size = ino.i_size;
    
    // For regular files in rev >= 1, i_dir_acl stores upper 32 bits of size
    // (This allows files > 4GB)
    uint16_t file_type = ino.i_mode & EXT2_S_IFMT;
    if (fs.sb.s_rev_level >= 1 && file_type == EXT2_S_IFREG) {
        size |= static_cast<uint64_t>(ino.i_dir_acl) << 32;
    }
    
    return size;
}

// ===========================================================================
// File Type Helpers
// ===========================================================================

static inline bool is_dir(const Ext2Inode& ino) {
    return (ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFDIR;
}

static inline bool is_regular(const Ext2Inode& ino) {
    return (ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFREG;
}

static inline bool is_symlink(const Ext2Inode& ino) {
    return (ino.i_mode & EXT2_S_IFMT) == EXT2_S_IFLNK;
}

// Get file type character for ls display
static char get_type_char(const Ext2Inode& ino) {
    switch (ino.i_mode & EXT2_S_IFMT) {
        case EXT2_S_IFREG:  return '-';  // Regular file
        case EXT2_S_IFDIR:  return 'd';  // Directory
        case EXT2_S_IFLNK:  return 'l';  // Symbolic link
        case EXT2_S_IFBLK:  return 'b';  // Block device
        case EXT2_S_IFCHR:  return 'c';  // Character device
        case EXT2_S_IFIFO:  return 'p';  // FIFO/pipe
        case EXT2_S_IFSOCK: return 's';  // Socket
        default:            return '?';  // Unknown
    }
}

// Get file type string for display
static const char* get_type_string(uint8_t file_type) {
    switch (file_type) {
        case EXT2_FT_REG_FILE: return "FILE";
        case EXT2_FT_DIR:      return "DIR ";
        case EXT2_FT_SYMLINK:  return "LINK";
        case EXT2_FT_CHRDEV:   return "CHR ";
        case EXT2_FT_BLKDEV:   return "BLK ";
        case EXT2_FT_FIFO:     return "FIFO";
        case EXT2_FT_SOCK:     return "SOCK";
        default:               return "??? ";
    }
}

// ===========================================================================
// Block Iteration (handles all indirection levels)
// ===========================================================================

/*
 * Iterate over all data blocks of an inode, calling the callback for each.
 * Handles:
 *   - Direct blocks (i_block[0-11])
 *   - Single indirect (i_block[12])
 *   - Double indirect (i_block[13])
 *   - Triple indirect (i_block[14])
 * 
 * The callback receives the block number and should return true to continue,
 * false to stop iteration.
 */
static void iterate_blocks(const Fs& fs, const Ext2Inode& ino,
                           std::function<bool(uint32_t block_num)> callback) {
    std::vector<uint32_t> ptrs(fs.ptrs_per_block);
    std::vector<uint32_t> ptrs2(fs.ptrs_per_block);
    std::vector<uint32_t> ptrs3(fs.ptrs_per_block);
    
    // Process direct blocks (0-11)
    for (int i = 0; i < 12; i++) {
        if (ino.i_block[i] == 0) continue;
        if (!callback(ino.i_block[i])) return;
    }
    
    // Single indirect block (12)
    if (ino.i_block[12] != 0) {
        read_block(fs, ino.i_block[12], ptrs.data());
        for (uint32_t i = 0; i < fs.ptrs_per_block; i++) {
            if (ptrs[i] == 0) continue;
            if (!callback(ptrs[i])) return;
        }
    }
    
    // Double indirect block (13)
    if (ino.i_block[13] != 0) {
        read_block(fs, ino.i_block[13], ptrs.data());
        for (uint32_t i = 0; i < fs.ptrs_per_block; i++) {
            if (ptrs[i] == 0) continue;
            read_block(fs, ptrs[i], ptrs2.data());
            for (uint32_t j = 0; j < fs.ptrs_per_block; j++) {
                if (ptrs2[j] == 0) continue;
                if (!callback(ptrs2[j])) return;
            }
        }
    }
    
    // Triple indirect block (14)
    if (ino.i_block[14] != 0) {
        read_block(fs, ino.i_block[14], ptrs.data());
        for (uint32_t i = 0; i < fs.ptrs_per_block; i++) {
            if (ptrs[i] == 0) continue;
            read_block(fs, ptrs[i], ptrs2.data());
            for (uint32_t j = 0; j < fs.ptrs_per_block; j++) {
                if (ptrs2[j] == 0) continue;
                read_block(fs, ptrs2[j], ptrs3.data());
                for (uint32_t k = 0; k < fs.ptrs_per_block; k++) {
                    if (ptrs3[k] == 0) continue;
                    if (!callback(ptrs3[k])) return;
                }
            }
        }
    }
}

// ===========================================================================
// Directory Operations
// ===========================================================================

// Structure to hold directory entry information
struct DirEntry {
    uint32_t inode;
    uint8_t file_type;
    std::string name;
};

// Read all entries from a directory inode
static std::vector<DirEntry> read_directory(const Fs& fs, const Ext2Inode& dir_ino) {
    std::vector<DirEntry> entries;
    std::vector<uint8_t> block_buf(fs.block_size);
    
    iterate_blocks(fs, dir_ino, [&](uint32_t block_num) -> bool {
        read_block(fs, block_num, block_buf.data());
        
        uint32_t offset = 0;
        while (offset + sizeof(Ext2DirEntry) <= fs.block_size) {
            auto* de = reinterpret_cast<Ext2DirEntry*>(block_buf.data() + offset);
            
            // rec_len of 0 would cause infinite loop
            if (de->rec_len == 0) break;
            
            // Valid entry?
            if (de->inode != 0 && de->name_len > 0) {
                // Make sure name doesn't go past block boundary
                uint32_t name_start = offset + sizeof(Ext2DirEntry);
                if (name_start + de->name_len <= fs.block_size) {
                    DirEntry entry;
                    entry.inode = de->inode;
                    entry.file_type = de->file_type;
                    entry.name = std::string(
                        reinterpret_cast<char*>(block_buf.data() + name_start),
                        de->name_len
                    );
                    entries.push_back(entry);
                }
            }
            
            offset += de->rec_len;
            if (offset >= fs.block_size) break;
        }
        
        return true;  // Continue to next block
    });
    
    return entries;
}

// Find a file by name in a directory, returns inode number or 0 if not found
static uint32_t find_entry(const Fs& fs, const Ext2Inode& dir_ino, const std::string& name) {
    auto entries = read_directory(fs, dir_ino);
    for (const auto& e : entries) {
        if (e.name == name) {
            return e.inode;
        }
    }
    return 0;
}

// ===========================================================================
// Command: ls (List Directory)
// ===========================================================================

static void cmd_ls(const Fs& fs) {
    // Read root inode (always inode 2)
    Ext2Inode root_ino = read_inode(fs, EXT2_ROOT_INO);
    
    if (!is_dir(root_ino)) {
        die_msg("Root inode is not a directory!");
    }
    
    std::cout << "Contents of root directory (inode " << EXT2_ROOT_INO << "):\n";
    std::cout << std::string(50, '-') << "\n";
    std::cout << std::left << std::setw(8) << "TYPE" 
              << std::setw(10) << "INODE" 
              << std::setw(12) << "SIZE" 
              << "NAME\n";
    std::cout << std::string(50, '-') << "\n";
    
    auto entries = read_directory(fs, root_ino);
    
    for (const auto& entry : entries) {
        // Read inode to get more info
        Ext2Inode ino = read_inode(fs, entry.inode);
        uint64_t size = inode_file_size(fs, ino);
        
        std::cout << std::left 
                  << std::setw(8) << get_type_string(entry.file_type)
                  << std::setw(10) << entry.inode
                  << std::setw(12) << size
                  << entry.name;
        
        // For symlinks, we could show the target here
        if (is_symlink(ino)) {
            std::cout << " -> (symlink)";
        }
        
        std::cout << "\n";
    }
    
    std::cout << std::string(50, '-') << "\n";
    std::cout << "Total entries: " << entries.size() << "\n";
}

// ===========================================================================
// Command: cp (Copy File)
// ===========================================================================

static void cmd_cp(const Fs& fs, const std::string& filename) {
    // Read root directory
    Ext2Inode root_ino = read_inode(fs, EXT2_ROOT_INO);
    
    if (!is_dir(root_ino)) {
        die_msg("Root inode is not a directory!");
    }
    
    // Find the file in root directory
    uint32_t file_inode_num = find_entry(fs, root_ino, filename);
    
    if (file_inode_num == 0) {
        die_msg("File not found in root directory: " + filename);
    }
    
    // Read file's inode
    Ext2Inode file_ino = read_inode(fs, file_inode_num);
    
    // Check file type
    if (is_dir(file_ino)) {
        die_msg("'" + filename + "' is a directory, cannot copy");
    }
    
    if (is_symlink(file_ino)) {
        // For small symlinks, target is stored in i_block directly
        // For larger symlinks, it's stored in data blocks
        std::cerr << "Warning: '" << filename << "' is a symbolic link\n";
    }
    
    if (!is_regular(file_ino) && !is_symlink(file_ino)) {
        die_msg("'" + filename + "' is not a regular file");
    }
    
    uint64_t file_size = inode_file_size(fs, file_ino);
    
    std::cout << "Copying '" << filename << "' (" << file_size << " bytes)...\n";
    
    // Create output file
    int out_fd = ::open(filename.c_str(), O_CREAT | O_TRUNC | O_WRONLY, 0644);
    if (out_fd < 0) {
        die("Cannot create output file '" + filename + "'");
    }
    
    // Copy file data
    std::vector<uint8_t> block_buf(fs.block_size);
    uint64_t remaining = file_size;
    uint64_t written = 0;
    
    iterate_blocks(fs, file_ino, [&](uint32_t block_num) -> bool {
        if (remaining == 0) return false;
        
        read_block(fs, block_num, block_buf.data());
        
        size_t to_write = (remaining > fs.block_size) 
                          ? fs.block_size 
                          : static_cast<size_t>(remaining);
        
        ssize_t w = ::write(out_fd, block_buf.data(), to_write);
        if (w < 0) {
            ::close(out_fd);
            die("Write error");
        }
        if (static_cast<size_t>(w) != to_write) {
            ::close(out_fd);
            die_msg("Short write: wrote " + std::to_string(w) + 
                    " bytes, expected " + std::to_string(to_write));
        }
        
        remaining -= to_write;
        written += to_write;
        
        return remaining > 0;
    });
    
    ::close(out_fd);
    
    if (remaining != 0) {
        std::cerr << "Warning: " << remaining << " bytes could not be copied "
                  << "(file may be sparse or corrupted)\n";
    }
    
    std::cout << "Successfully copied " << written << " bytes to '" << filename << "'\n";
}

// ===========================================================================
// Main Entry Point
// ===========================================================================

static void print_usage(const char* prog_name) {
    std::cerr << "EXT2 File System Image Reader\n\n"
              << "Usage:\n"
              << "  " << prog_name << " <image.img> ls\n"
              << "      List all files and directories in the root directory\n\n"
              << "  " << prog_name << " <image.img> cp <filename>\n"
              << "      Copy a file from the image to the current directory\n\n"
              << "Examples:\n"
              << "  " << prog_name << " my_partition.img ls\n"
              << "  " << prog_name << " my_partition.img cp hello.txt\n";
}

int main(int argc, char** argv) {
    // Parse command line arguments
    if (argc < 3) {
        print_usage(argv[0]);
        return 1;
    }
    
    std::string image_path = argv[1];
    std::string command = argv[2];
    
    // Open the EXT2 image
    Fs fs;
    fs_open(fs, image_path);
    
    int exit_code = 0;
    
    // Execute command
    if (command == "ls") {
        cmd_ls(fs);
    } else if (command == "cp") {
        if (argc < 4) {
            std::cerr << "Error: 'cp' command requires a filename argument\n\n";
            print_usage(argv[0]);
            exit_code = 1;
        } else {
            std::string filename = argv[3];
            cmd_cp(fs, filename);
        }
    } else {
        std::cerr << "Error: Unknown command '" << command << "'\n\n";
        print_usage(argv[0]);
        exit_code = 1;
    }
    
    // Cleanup
    fs_close(fs);
    
    return exit_code;
}
