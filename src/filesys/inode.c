#include "filesys/inode.h"
#include <list.h>
#include <debug.h>
#include <round.h>
#include <string.h>
#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "threads/malloc.h"
#include <stdio.h>
#include "cache.h"
#include "threads/synch.h"


static uint8_t zero_sector[BLOCK_SECTOR_SIZE];

struct lock extend_lock;

static size_t inode_grow (struct inode_disk *inode_data, off_t size, 
                          off_t offset);


/* Returns the number of sectors to allocate for an inode SIZE
   bytes long. */
static inline size_t
bytes_to_sectors (off_t size)
{
  return DIV_ROUND_UP (size, BLOCK_SECTOR_SIZE);
}

/* Returns the block device sector that contains byte offset POS
   within INODE.
   Returns -1 if INODE does not contain data for a byte at offset
   POS. */
static block_sector_t
byte_to_sector (const struct inode_disk *data, off_t pos)
{
  ASSERT (data != NULL);
  if (pos < 0)
    return -1;

  /* How many sectors into the inode pos is */
  int idx = pos / BLOCK_SECTOR_SIZE;

  /* Within direct block range */
  if (idx < DIRECT_BLOCKS)
    return data->direct[idx];

  /* Within indirect block range */
  idx -= DIRECT_BLOCKS;
  if (idx < INDIRECT_BLOCKS)
  {
    block_sector_t sector;
    cache_read (data->indirect, &sector, 
                idx * sizeof (block_sector_t), 
                sizeof (block_sector_t));
    return sector;
  }

  /* Within doubly indirect range */
  idx -= INDIRECT_BLOCKS;
  if (idx < INDIRECT_BLOCKS * INDIRECT_BLOCKS)
  {
    int outer_idx = idx / INDIRECT_BLOCKS;
    int inner_idx = idx % INDIRECT_BLOCKS;

    block_sector_t inner_indirect_sector;
    cache_read (data->double_indirect, &inner_indirect_sector, 
               outer_idx * sizeof (block_sector_t), 
               sizeof (block_sector_t));
    
    block_sector_t sector;
    cache_read (inner_indirect_sector, &sector,
               inner_idx * sizeof (block_sector_t), 
               sizeof (block_sector_t));
    
    return sector;
  }

  return -1;
}

/* List of open inodes, so that opening a single inode twice
   returns the same `struct inode'. */
static struct list open_inodes;

/* Initializes the inode module. */
void
inode_init (void) 
{
  list_init (&open_inodes);
  lock_init(&extend_lock);
}

/* Frees the direct, indirect and double indirect blocks of disk_inode,
which has allocated SECTOR_COUNT amount of sectors. Does NOT free 
the disk_inode on disk, which must be done by the caller. */
void 
inode_free (size_t sector_count, struct inode_disk* disk_inode)
{
  size_t remaining = sector_count;
  
  /* Free direct blocks */
  for (size_t i = 0; i < sector_count && i < DIRECT_BLOCKS; i++)
  {
    free_map_release(disk_inode->direct[i], 1);
  }
  
  if (sector_count > DIRECT_BLOCKS)
  {
    remaining -= DIRECT_BLOCKS;

    /* Free indirect blocks */
    for (size_t i = 0; i < remaining && i < INDIRECT_BLOCKS; i++)
    {
      block_sector_t sector;
      cache_read(disk_inode->indirect, &sector, 
                 i * sizeof(block_sector_t), sizeof(block_sector_t));
      free_map_release(sector, 1);
    }
    
    /* Free the indirect block itself */
    free_map_release(disk_inode->indirect, 1);

    if (remaining > INDIRECT_BLOCKS)
    {
      remaining -= INDIRECT_BLOCKS;
      size_t indirect_block_count = DIV_ROUND_UP(remaining, 
                                    INDIRECT_BLOCKS);

      /* Free double indirect blocks */
      for (size_t j = 0; j < indirect_block_count 
           && j < INDIRECT_BLOCKS; j++)
      {
        /* Get pointer to this indirect block */
        block_sector_t indirect_sector;
        cache_read(disk_inode->double_indirect, &indirect_sector,
                   j * sizeof (block_sector_t), 
                   sizeof (block_sector_t));

        /* Free all data blocks in this indirect block */
        size_t direct_block_count = remaining < INDIRECT_BLOCKS ? 
                                    remaining : INDIRECT_BLOCKS;
        for (size_t k = 0; k < direct_block_count 
             && k < INDIRECT_BLOCKS; k++)
        {
          block_sector_t data_sector;
          cache_read (indirect_sector, &data_sector,
                     k * sizeof (block_sector_t), 
                     sizeof (block_sector_t));
          free_map_release(data_sector, 1);
        }
        
        /* Free the indirect block itself */
        free_map_release(indirect_sector, 1);
        remaining -= INDIRECT_BLOCKS;
      }
      
      /* Free the double indirect block */
      free_map_release(disk_inode->double_indirect, 1);
    }
  }
}

/* Initializes an inode with LENGTH bytes of data and
   writes the new inode to sector SECTOR on the file system
   device.
   Returns true if successful.
   Returns false if memory or disk allocation fails. */
bool
inode_create (block_sector_t sector, off_t length, bool is_dir)
{
  ASSERT(length >= 0);

  struct inode_disk *disk_inode = calloc(1, sizeof *disk_inode);
  if (disk_inode == NULL)
    return false;

  disk_inode->magic = INODE_MAGIC;
  disk_inode->length = 0;  
  disk_inode->is_dir = is_dir;

  cache_write(sector, disk_inode, 0, BLOCK_SECTOR_SIZE);

  /* Use inode_grow to allocate space and initialize blocks */
  size_t grown = inode_grow(disk_inode, length, 0);
  if (grown < bytes_to_sectors(length)) {
    inode_free(grown, disk_inode);
    free(disk_inode);
    return false;
  }

  disk_inode->length = length;
  cache_write(sector, disk_inode, 0, BLOCK_SECTOR_SIZE);
  free(disk_inode);
  return true;
}


/* Reads an inode from SECTOR
   and returns a `struct inode' that contains it.
   Returns a null pointer if memory allocation fails. */
struct inode *
inode_open (block_sector_t sector) 
{
  struct list_elem *e;
  struct inode *inode;

  /* Check whether this inode is already open. */
  for (e = list_begin (&open_inodes); e != list_end (&open_inodes);
       e = list_next (e)) 
    {
      inode = list_entry (e, struct inode, elem);
      if (inode->sector == sector) 
        {
          inode_reopen (inode);
          return inode; 
        }
    }

  /* Allocate memory. */
  inode = malloc (sizeof *inode);
  if (inode == NULL)
    return NULL;

  /* Initialize. */
  list_push_front (&open_inodes, &inode->elem);

  struct inode_disk disk_inode;
  cache_read(sector, &disk_inode, 0, sizeof disk_inode);

  inode->is_dir = disk_inode.is_dir;
  lock_init (&inode->dir_lock);
  inode->sector = sector;
  inode->open_cnt = 1;
  inode->deny_write_cnt = 0;
  inode->removed = false;
  return inode;
}

/* Reopens and returns INODE. */
struct inode *
inode_reopen (struct inode *inode)
{
  if (inode != NULL)
    inode->open_cnt++;
  return inode;
}

/* Returns INODE's inode number. */
block_sector_t
inode_get_inumber (const struct inode *inode)
{
  return inode->sector;
}

/* Closes INODE and writes it to disk.
   If this was the last reference to INODE, frees its memory.
   If INODE was also a removed inode, frees its blocks. */
void
inode_close (struct inode *inode) 
{
  /* Ignore null pointer. */
  if (inode == NULL)
    return;

  /* Release resources if this was the last opener. */
  if (--inode->open_cnt == 0)
    {
      /* Remove from inode list and release lock. */
      list_remove (&inode->elem);
 
      /* Deallocate blocks if removed. */
      if (inode->removed) 
      {
        struct inode_disk inode_data;
        cache_read(inode->sector, &inode_data, 0, BLOCK_SECTOR_SIZE);

        size_t length = inode_data.length;
        size_t total_sectors = bytes_to_sectors(length);
        inode_free(total_sectors, &inode_data);
        free_map_release(inode->sector, 1);
      }
      free (inode); 
    }
}

/* Marks INODE to be deleted when it is closed by the last caller who
   has it open. */
void
inode_remove (struct inode *inode) 
{
  ASSERT (inode != NULL);
  inode->removed = true;
}

/* Reads SIZE bytes from INODE into BUFFER, starting at position 
   OFFSET. Returns the number of bytes actually read, which may be 
   less than SIZE if an error occurs or end of file is reached. */
off_t
inode_read_at (struct inode *inode, void *buffer_, off_t size, 
               off_t offset)
{
  uint8_t *buffer = buffer_;
  off_t bytes_read = 0;
  struct inode_disk inode_data;
  cache_read(inode->sector, &inode_data, 0, BLOCK_SECTOR_SIZE);

  while (size > 0) 
    {
      /* Disk sector to read, starting byte offset within sector. */
      block_sector_t sector_idx = byte_to_sector (&inode_data,
                                                  offset);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;

      /* Bytes left in inode, bytes left in sector, 
         lesser of the two. */
      off_t inode_left = inode_data.length - offset;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? 
                     inode_left : sector_left;

      /* Number of bytes to actually copy out of this sector. */
      int chunk_size = size < min_left ? size : min_left;
      if (chunk_size <= 0)
      {
        break;
      }

      cache_read (sector_idx, buffer + bytes_read, sector_ofs, 
                  chunk_size);

      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_read += chunk_size;
    }

  return bytes_read;
}

/* Grows a file to accomodate a write of size bytes starting at 
offset. */
static size_t 
inode_grow (struct inode_disk *inode_data, off_t size, off_t offset)
{
    /* How many sectors we need after growing SIZE bytes at OFFSET. */
    size_t new_sector_count = DIV_ROUND_UP(size + offset, 
                                          BLOCK_SECTOR_SIZE);

    /* How many sectors we currently have allocated. */
    size_t cur_sector_count = DIV_ROUND_UP(inode_data->length, 
                                            BLOCK_SECTOR_SIZE);

    /* If no new sectors are needed, just return. */
    if (new_sector_count <= cur_sector_count)
        return cur_sector_count;

    size_t sector_index = cur_sector_count; 

    /* Allocate in direct blocks until DIRECT_BLOCKS */
    for (; 
         sector_index < new_sector_count 
         && sector_index < DIRECT_BLOCKS; 
         sector_index++)
    {
        if (!free_map_allocate(1, &inode_data->direct[sector_index]))
            return sector_index; 

        /* Zero out the new sector. */
        cache_write(inode_data->direct[sector_index],
                    zero_sector, 0, BLOCK_SECTOR_SIZE);
    }

    /* Allocate inside the single INDIRECT block if we 
       cross DIRECT_BLOCKS. */
    if (sector_index < new_sector_count)
    {
        /* Allocate indirect blocks itself if needed . */
        if (cur_sector_count <= DIRECT_BLOCKS)
        {
            if (!free_map_allocate(1, &inode_data->indirect))
                return sector_index;
            cache_write(inode_data->indirect, zero_sector, 0, 
                        BLOCK_SECTOR_SIZE);
        }

        /* Allocate individual indirect blocks */
        for (; 
             sector_index < new_sector_count 
               && sector_index < DIRECT_BLOCKS + INDIRECT_BLOCKS;
             sector_index++)
        {
            size_t idx = sector_index - DIRECT_BLOCKS;
            block_sector_t new_sector;
            
            if (!free_map_allocate(1, &new_sector))
                break;

            /* Write new sector to the indirect block */
            cache_write(inode_data->indirect, &new_sector,
                        idx * sizeof(block_sector_t), 
                        sizeof(block_sector_t));

            cache_write(new_sector, zero_sector, 0, 
                        BLOCK_SECTOR_SIZE);
        }
    }

    /* Allocate inside double indirect blocks if we exceed 
       DIRECT + INDIRECT. */
     
    if (sector_index < new_sector_count)
    {
        /* Allocate double indirect if needed. */
        size_t threshold = DIRECT_BLOCKS + INDIRECT_BLOCKS;
        if (cur_sector_count <= threshold)
        {
            if (!free_map_allocate (1, &inode_data->double_indirect))
                return sector_index;            
            cache_write(inode_data->double_indirect, zero_sector, 0,  
                        BLOCK_SECTOR_SIZE);
        }
        for (;;)
        {
            if (sector_index >= new_sector_count)
                break;

            size_t idx = sector_index - (DIRECT_BLOCKS 
                                         + INDIRECT_BLOCKS);

            /* Ran out of space in double indirect */
            if (idx >= INDIRECT_BLOCKS * INDIRECT_BLOCKS)
                break; 
            size_t outer = idx / INDIRECT_BLOCKS;  
            size_t inner = idx % INDIRECT_BLOCKS;  

            /* If this outer indirect is the first time being used, 
               allocate new block for it. */
            size_t first_needed = DIRECT_BLOCKS + INDIRECT_BLOCKS 
                                 + outer * INDIRECT_BLOCKS;
            if (cur_sector_count <= first_needed)
            {
                block_sector_t new_indirect_sector;
                if (!free_map_allocate(1, &new_indirect_sector))
                    break;

                cache_write(inode_data->double_indirect, 
                            &new_indirect_sector,
                            outer * sizeof (block_sector_t), 
                            sizeof (block_sector_t));

                cache_write(new_indirect_sector, zero_sector, 0, 
                            BLOCK_SECTOR_SIZE);
            }

            /* Get the indirect block sector for this outer index */
            block_sector_t indirect_sector;
            cache_read(inode_data->double_indirect, &indirect_sector,
                       outer * sizeof(block_sector_t), 
                       sizeof(block_sector_t));

            /* Allocate block for inner block. */
            block_sector_t new_data_sector;
            if (!free_map_allocate(1, &new_data_sector))
                break;

            /* Write inner block to the outer indirect block block */
            cache_write(indirect_sector, &new_data_sector,
                        inner * sizeof(block_sector_t), 
                        sizeof(block_sector_t));

            cache_write(new_data_sector, zero_sector, 0, 
                        BLOCK_SECTOR_SIZE);
            sector_index++;
        }
    }

    /* Return how many sectors we managed to allocate. */
    return sector_index;
}

/* Writes SIZE bytes from BUFFER into INODE, starting at OFFSET.
   Returns the number of bytes actually written, which may be
   less than SIZE if end of file is reached or an error occurs.
   (Normally a write at end of file would extend the inode, but
   growth is not yet implemented.) */
off_t
inode_write_at (struct inode *inode, const void *buffer_, off_t size,
                off_t offset)
{

  const uint8_t *buffer = buffer_;
  off_t bytes_written = 0;


  if (inode->deny_write_cnt)
    return 0;

  struct inode_disk inode_data;
  cache_read(inode->sector, &inode_data, 0, BLOCK_SECTOR_SIZE);

  /* Grow file if needed before writing */
  if (size + offset > inode_data.length)
  {
        lock_acquire(&extend_lock);

    int sector_count = inode_grow (&inode_data, size, offset);
    inode_data.length = (size + offset < 
                         sector_count * BLOCK_SECTOR_SIZE)
      ? (size + offset)
      : (sector_count * BLOCK_SECTOR_SIZE); 
    cache_write(inode->sector, &inode_data, 0, BLOCK_SECTOR_SIZE);
        lock_release(&extend_lock);

  }

  while (size > 0) 
    {
      /* Sector to write, starting byte offset within sector. */
      block_sector_t sector_idx = byte_to_sector (&inode_data, offset);
      int sector_ofs = offset % BLOCK_SECTOR_SIZE;

      /* Bytes left in inode, bytes left in sector, lesser of the two. */
      off_t inode_left = inode_data.length - offset;
      int sector_left = BLOCK_SECTOR_SIZE - sector_ofs;
      int min_left = inode_left < sector_left ? inode_left : sector_left;

      /* Number of bytes to actually write into this sector. */
      int chunk_size = size < min_left ? size : min_left;
      if (chunk_size <= 0)
        break;

      cache_write(sector_idx, buffer + bytes_written, sector_ofs, 
                  chunk_size);

      /* Advance. */
      size -= chunk_size;
      offset += chunk_size;
      bytes_written += chunk_size;
    }

  return bytes_written;
}

/* Disables writes to INODE.
   May be called at most once per inode opener. */
void
inode_deny_write (struct inode *inode) 
{
  inode->deny_write_cnt++;
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
}

/* Re-enables writes to INODE.
   Must be called once by each inode opener who has called
   inode_deny_write() on the inode, before closing the inode. */
void
inode_allow_write (struct inode *inode) 
{
  ASSERT (inode->deny_write_cnt > 0);
  ASSERT (inode->deny_write_cnt <= inode->open_cnt);
  inode->deny_write_cnt--;
}

/* Returns the length, in bytes, of INODE's data. */
off_t
inode_length (const struct inode *inode)
{
  struct inode_disk data;
  cache_read(inode->sector, &data, 0, BLOCK_SECTOR_SIZE);

  return data.length;
}

/* Return if inode is a directory */
bool 
inode_is_dir(const struct inode *inode) 
{
  return inode->is_dir;
}

