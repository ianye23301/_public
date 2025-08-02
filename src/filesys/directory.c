#include "filesys/directory.h"
#include <stdio.h>
#include <string.h>
#include <round.h>
#include <list.h>
#include "filesys/filesys.h"
#include "filesys/cache.h"
#include "filesys/inode.h"
#include "threads/malloc.h"
#include "filesys/free-map.h"
#include "threads/palloc.h"
#include "threads/thread.h"
#include "threads/vaddr.h"



static void
strlcpy_page(char *dst, const char *src)
{
    size_t i = 0;
    /* Copy until either src ends or we reach PGSIZE–1 bytes. */
    while (i < PGSIZE - 1 && src[i] != '\0') {
        dst[i] = src[i];
        i++;
    }
    /* NUL‑terminate dst. */
    dst[i] = '\0';
}

/* Creates a directory with space for ENTRY_CNT entries in the
   given SECTOR.  Returns true if successful, false on failure. */
bool
dir_create (block_sector_t sector, size_t entry_cnt, block_sector_t parent)
{
  if (!inode_create (sector, entry_cnt * sizeof (struct dir_entry), true))
    return false;

  struct inode* new_inode = inode_open (sector); 
  if (new_inode == NULL)
  {
    struct inode_disk on_disk;
    cache_read (sector, &on_disk, 0, BLOCK_SECTOR_SIZE);
    size_t total_bytes  = on_disk.length;
    size_t sector_count = DIV_ROUND_UP(total_bytes, BLOCK_SECTOR_SIZE);
    inode_free (sector_count, &on_disk);
    free_map_release (sector, 1);
    return false;
  }

  struct dir* new = dir_open (new_inode);
  if (new == NULL)
    {
      inode_remove (new_inode);
      inode_close (new_inode);
      return false;
    }

  if (dir_add (new, ".", sector) && dir_add (new, "..", parent))
    {
      dir_close(new);
      return true;
    }

  inode_remove (new_inode);  // Mark for deletion
  dir_close(new);            // This will call inode_close internally
  return false;
}

/* Opens and returns the directory for the given INODE, of which
   it takes ownership.  Returns a null pointer on failure. */
struct dir *
dir_open (struct inode *inode) 
{
  struct dir *dir = calloc (1, sizeof *dir);
  if (inode != NULL && dir != NULL)
    {
      dir->inode = inode;
      dir->pos = 0;
      return dir;
    }
  else
    {
      inode_close (inode);
      free (dir);
      return NULL; 
    }
}

/* Opens the root directory and returns a directory for it.
   Return true if successful, false on failure. */
struct dir *
dir_open_root (void)
{
  return dir_open (inode_open (ROOT_DIR_SECTOR));
}

/* Opens and returns a new directory for the same inode as DIR.
   Returns a null pointer on failure. */
struct dir *
dir_reopen (struct dir *dir) 
{
  return dir_open (inode_reopen (dir->inode));
}

/* Destroys DIR and frees associated resources. */
void
dir_close (struct dir *dir) 
{
  if (dir != NULL)
    {
      inode_close (dir->inode);
      free (dir);
    }
}

/* Returns the inode encapsulated by DIR. */
struct inode *
dir_get_inode (struct dir *dir) 
{
  return dir->inode;
}

/* Searches DIR for a file with the given NAME.
   If successful, returns true, sets *EP to the directory entry
   if EP is non-null, and sets *OFSP to the byte offset of the
   directory entry if OFSP is non-null.
   otherwise, returns false and ignores EP and OFSP. */
static bool
lookup (const struct dir *dir, const char *name,
        struct dir_entry *ep, off_t *ofsp) 
{
  struct dir_entry e;
  size_t ofs;
  
  ASSERT (dir != NULL);
  ASSERT (name != NULL);

  for (ofs = 0; inode_read_at (dir->inode, &e, sizeof e, ofs) == sizeof e;
       ofs += sizeof e) 
    if (e.in_use && !strcmp (name, e.name)) 
      {
        if (ep != NULL)
          *ep = e;
        if (ofsp != NULL)
          *ofsp = ofs;
        return true;
      }
  return false;
}

/* Searches DIR for a file with the given NAME
   and returns true if one exists, false otherwise.
   On success, sets *INODE to an inode for the file, otherwise to
   a null pointer.  The caller must close *INODE. */
bool
dir_lookup (const struct dir *dir, const char *name,
            struct inode **inode) 
{
  struct dir_entry e;

  ASSERT (dir != NULL);
  ASSERT (name != NULL);
  lock_acquire (&dir->inode->dir_lock);

  if (lookup (dir, name, &e, NULL))
    *inode = inode_open (e.inode_sector);
  else
    *inode = NULL;
  
  lock_release (&dir->inode->dir_lock);
  return *inode != NULL;
}

/* Adds a file named NAME to DIR, which must not already contain a
   file by that name.  The file's inode is in sector
   INODE_SECTOR.
   Returns true if successful, false on failure.
   Fails if NAME is invalid (i.e. too long) or a disk or memory
   error occurs. */
bool
dir_add (struct dir *dir, const char *name, block_sector_t inode_sector)
{
  struct dir_entry e;
  off_t ofs;
  bool success = false;

  ASSERT (dir != NULL);
  ASSERT (name != NULL);

  /* Check NAME for validity. */
  if (*name == '\0' || strlen (name) > NAME_MAX)
    return false;

  lock_acquire (&dir->inode->dir_lock);


  /* Check that NAME is not in use. */
  if (lookup (dir, name, NULL, NULL))
    goto done;

  /* Set OFS to offset of free slot.
     If there are no free slots, then it will be set to the
     current end-of-file.
     
     inode_read_at() will only return a short read at end of file.
     Otherwise, we'd need to verify that we didn't get a short
     read due to something intermittent such as low memory. */
  for (ofs = 0; inode_read_at (dir->inode, &e, sizeof e, ofs) == sizeof e;
       ofs += sizeof e) 
    if (!e.in_use)
      break;

  /* Write slot. */
  e.in_use = true;
  strlcpy (e.name, name, sizeof e.name);
  e.inode_sector = inode_sector;
  success = inode_write_at (dir->inode, &e, sizeof e, ofs) == sizeof e;

 done:
  lock_release (&dir->inode->dir_lock);
  return success;
}

/* Removes any entry for NAME in DIR.
   Returns true if successful, false on failure,
   which occurs only if there is no file with the given NAME. */
bool
dir_remove (struct dir *dir, const char *name) 
{
  struct dir_entry e;
  struct inode *inode = NULL;
  bool success = false;
  off_t ofs;

  ASSERT (dir != NULL);
  ASSERT (name != NULL);
  lock_acquire (&dir->inode->dir_lock);

  /* Find directory entry. */
  if (!lookup (dir, name, &e, &ofs))
    goto done;

  /* Open inode. */
  inode = inode_open (e.inode_sector);
  if (inode == NULL)
    goto done;

  /* Erase directory entry. */
  e.in_use = false;
  if (inode_write_at (dir->inode, &e, sizeof e, ofs) != sizeof e) 
    goto done;

  /* Remove inode. */
  inode_remove (inode);
  success = true;

 done:
  lock_release (&dir->inode->dir_lock);
  inode_close (inode);
  return success;
}

/* Reads the next directory entry in DIR and stores the name in
   NAME.  Returns true if successful, false if the directory
   contains no more entries. */
bool
dir_readdir (struct dir *dir, char name[NAME_MAX + 1])
{
  struct dir_entry e;
  lock_acquire (&dir->inode->dir_lock);
  while (inode_read_at (dir->inode, &e, sizeof e, dir->pos) == sizeof e) 
  {
    dir->pos += sizeof e;
    if (!e.in_use)
      continue;

    /* Skip “.” and “..” entries */
    if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0)
      continue;

    strlcpy (name, e.name, NAME_MAX + 1);
    lock_release (&dir->inode->dir_lock);
    return true;
  }
  lock_release (&dir->inode->dir_lock);
  return false;
}

/* Helper function that takes an inode for a directory and checks 
whether it's empty. */
bool 
is_empty_dir (struct inode* inode) 
{
    struct dir_entry e;
    off_t ofs = 0;

    while (inode_read_at (inode, &e, sizeof e, ofs) == sizeof e) 
    {
        ofs += sizeof e;
        if (!e.in_use)
            continue;
        if (strcmp(e.name, ".") == 0 || strcmp(e.name, "..") == 0)
            continue;
        return false;
    }
    return true;
}

/* Takes a filepath and stores the name of the actual file 
or directory into FILENAME, returning the directory it belongs to. 
Caller must close the directory. Path names are not allowed to 
have trailing slashes. */

struct dir *
parse_filepath (const char *path, char filename[NAME_MAX + 1]) 
{
    ASSERT(path != NULL);

    /* Handle root separately */
    if (strcmp (path, "/") == 0) 
    {
      strlcpy (filename, ".", NAME_MAX + 1);
      return dir_open_root();
    }
    
    /* Disallow trailing slashes */
    size_t len = strlen(path);
    if ((len > 1 && path[len - 1] == '/') || (len == 0) )
        return NULL;
    
    /* Copy path */
    char* fn_copy = palloc_get_page(0);    
    if (fn_copy == NULL)
      return NULL;

    struct dir* cur = NULL;
  
    /* Decide whether path is relative or absolute */
    if (path[0] == '/')
      cur = dir_open_root ();
    else 
      cur = dir_reopen (thread_current()->dir);

    if (cur == NULL)
    {
      palloc_free_page(fn_copy);
      return NULL;
    }

    strlcpy_page (fn_copy, path);

    char* save_ptr;
    char* token = strtok_r (fn_copy, "/", &save_ptr);
    char* next_token = NULL;
    
    while (token != NULL) 
    {
        if (strlen (token) > NAME_MAX)
        {
          dir_close (cur);
          palloc_free_page (fn_copy);
          return NULL;
        }
        next_token = strtok_r (NULL, "/", &save_ptr);
        
        /* Reached final token, keep directory open. */
        if (next_token == NULL) 
        {
            strlcpy (filename, token, NAME_MAX + 1);
            palloc_free_page (fn_copy);
            return cur;
        }

        struct inode* inode = NULL;
        /* Find token in current directory */
        if (!dir_lookup (cur, token, &inode))
        {
          dir_close (cur);
          palloc_free_page (fn_copy);
          return NULL;
        }

        /* Open next directory */
        struct dir* next = dir_open (inode);
        if (next == NULL)
        {
          dir_close (cur);
          inode_close (inode);
          palloc_free_page (fn_copy);
          return NULL;
        }

        dir_close (cur);
        cur = next;
        token = next_token;
    }
    palloc_free_page (fn_copy);
    return cur;
}
