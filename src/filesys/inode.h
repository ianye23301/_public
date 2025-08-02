#ifndef FILESYS_INODE_H
#define FILESYS_INODE_H

#include <stdbool.h>
#include "filesys/off_t.h"
#include "devices/block.h"
#include <list.h>
#include "threads/synch.h"



/* Identifies an inode. */
#define INODE_MAGIC 0x494e4f44

#define DIRECT_BLOCKS 123
#define INDIRECT_BLOCKS 128
#define MAX_BLOCKS 124+128+(128*128)


struct bitmap;

/* In-memory inode. */
struct inode 
  {
    struct list_elem elem;              /* Element in inode list. */
    block_sector_t sector;              /* Sector number of disk location. */
    int open_cnt;                       /* Number of openers. */
    bool removed;                       /* True if deleted, false otherwise. */
    int deny_write_cnt;                 /* 0: writes ok, >0: deny writes. */
    bool is_dir;                        /* Whether this inode is a directory */
    struct lock dir_lock;               /* Lock protecting directory operations if it is a directory */
  };

/* On-disk inode.
   Must be exactly BLOCK_SECTOR_SIZE bytes long. */
struct inode_disk
  {
    off_t length;                           /* File size in bytes. */
    unsigned magic;                         /* Magic number. */
    bool is_dir;                            /* Inode is a directory */
    uint8_t unused[3];                      /* Padding to align to 4 bytes */ 
    block_sector_t direct[DIRECT_BLOCKS];   /* Array of direct block sectors */
    block_sector_t indirect;                /* Sector number of indirect block */
    block_sector_t double_indirect;         /* Sector number of double indirect block */
  };

void inode_init (void);
bool inode_create (block_sector_t, off_t, bool);
struct inode *inode_open (block_sector_t);
struct inode *inode_reopen (struct inode *);
block_sector_t inode_get_inumber (const struct inode *);
void inode_close (struct inode *);
void inode_remove (struct inode *);
off_t inode_read_at (struct inode *, void *, off_t size, off_t offset);
off_t inode_write_at (struct inode *, const void *, off_t size, off_t offset);
void inode_deny_write (struct inode *);
void inode_allow_write (struct inode *);
off_t inode_length (const struct inode *);
bool inode_is_dir(const struct inode *inode);
void inode_free (size_t sector_count, struct inode_disk* disk_inode);

#endif /* filesys/inode.h */
