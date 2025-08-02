#include "userprog/syscall.h"
#include "userprog/process.h"
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <round.h>
#include <syscall-nr.h>
#include "threads/interrupt.h"
#include "lib/user/syscall.h"
#include "threads/thread.h"
#include "filesys/filesys.h"
#include "filesys/free-map.h"
#include "filesys/inode.h"
#include "filesys/cache.h"
#include "filesys/file.h"
#include "threads/vaddr.h"
#include "pagedir.h"
#include "devices/input.h"
#include "devices/shutdown.h"
#include "threads/synch.h"
#include "threads/malloc.h"
#include "filesys/directory.h"


static void syscall_handler (struct intr_frame *);

/* Lock for the file system, which must be shared across threads */
struct lock file_lock;

void
syscall_init (void) 
{
  intr_register_int (0x30, 3, INTR_ON, syscall_handler, "syscall");
  lock_init (&file_lock);
}


/* Memory validation function for user provided pointers: 
   checks whether or not ptr is below PHYS_BASE and 
   if it's mapped to a valid memory address. 
   Pointers are four bytes, so we check both ends. 
   Exits thread if invalid. */
void
is_valid_vaddr (const void *ptr, size_t length) 
{

  void *vaddr;
  if (ptr == NULL)
    exit (-1);
  
  /* Below PHYS_BASE check */
  if (!is_user_vaddr (ptr) || !is_user_vaddr (ptr + length - 1))
    exit (-1);
  
  vaddr = pagedir_get_page (thread_current ()->pagedir, ptr);
  void* vaddr_end = pagedir_get_page (thread_current ()->pagedir, 
                                      ptr + length - 1);
  /* Properly mapped check */
  if (vaddr == NULL || vaddr_end == NULL)
    exit (-1);
}


/* Chooses one of several syscalls to run based on the syscall number */
static void
syscall_handler (struct intr_frame *f UNUSED) 
{  

  /* Validate the syscall number pointer */
  is_valid_vaddr (f->esp, sizeof(int));
  int syscall_num = *(int *) f->esp;

  /* Store the three possible arguments to the syscall */
  void *arg1 = f->esp + sizeof (void *) * 1;
  void *arg2 = f->esp + sizeof (void *) * 2;
  void *arg3 = f->esp + sizeof (void *) * 3;

  char* filename;
  int fd;
  char* dir;


  /* Note that we validate all of the arguments in the cases 
     since we don't use all of them for every syscall. */
     
  switch (syscall_num) 
  {
    case SYS_HALT:

      halt ();
      break;

    case SYS_EXIT:

      is_valid_vaddr (arg1, sizeof (int));
      int status = *(int*) arg1;      

      exit (status);
      break;

    case SYS_EXEC:
    
      is_valid_vaddr (arg1, sizeof(void *));
      const char *cmd_line = *(char**) arg1;
      is_valid_vaddr(cmd_line, sizeof(char *));
      is_valid_vaddr(cmd_line, strlen(cmd_line) + 1);
      f->eax = exec (cmd_line);
      break;

    case SYS_WAIT:

      is_valid_vaddr (arg1, sizeof (tid_t));
      tid_t pid = *(tid_t*) arg1;

      f->eax = wait (pid);
      break;

    case SYS_CREATE:
    
      is_valid_vaddr (arg1, sizeof (void *));
      filename = *(char**) arg1;
      is_valid_vaddr (filename, sizeof (char *));
      is_valid_vaddr (filename, strlen(filename) + 1);

      is_valid_vaddr (arg2, sizeof (off_t));
      off_t initial_size = *(off_t *) arg2;

      f->eax = create (filename, initial_size);
      break;

    case SYS_REMOVE:

      is_valid_vaddr (arg1, sizeof (void *));
      filename = *(char**) arg1;
      is_valid_vaddr (filename, strlen(filename) + 1);

      f->eax = remove (filename);
      break;

    case SYS_OPEN:

      is_valid_vaddr (arg1, sizeof (void *));
      filename = *(char**) arg1;
      is_valid_vaddr (filename, sizeof (char*));
      is_valid_vaddr (filename, strlen(filename) + 1);

      f->eax = open (filename);
      break;

    case SYS_FILESIZE:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;

      f->eax = filesize (fd);
      break;

    case SYS_READ:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;

      is_valid_vaddr (arg2, sizeof (void *));
      void *buffer_read = arg2;
      void* buf_read = *(void**) buffer_read;


      is_valid_vaddr (arg3, sizeof (size_t));
      size_t size_read = *(size_t *) arg3;

      is_valid_vaddr (buf_read, sizeof (void *));
      is_valid_vaddr (buf_read, size_read);

      f->eax = read (fd, buffer_read, size_read);
      break;

    case SYS_WRITE:   
      
      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;

      is_valid_vaddr (arg2, sizeof (void *));
      const void *buffer_write = arg2;
      void* buf_write = *(void**) buffer_write;


      is_valid_vaddr (arg3, sizeof (size_t));
      size_t size_write = *(size_t *) arg3;

      is_valid_vaddr (buf_write, sizeof (void *));
      is_valid_vaddr (buf_write, size_write);

      f->eax = write (fd, buffer_write, size_write);
      break;

    case SYS_SEEK:

      is_valid_vaddr (arg1, sizeof (int));
      int fd = *(int*) arg1;

      is_valid_vaddr (arg2, sizeof (size_t));
      size_t position = *(size_t *) arg2;

      seek (fd, position);
      break;

    case SYS_TELL:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;

      f->eax = tell (fd);
      break;
      
    case SYS_CLOSE:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;

      close (fd);
      break;

    case SYS_CHDIR:

      is_valid_vaddr (arg1, sizeof (void *));
      dir = *(char**) arg1;
      is_valid_vaddr (dir, sizeof (char*));
      is_valid_vaddr (dir, strlen(dir) + 1);

      f->eax = chdir (dir);
      break;

    case SYS_MKDIR:

      is_valid_vaddr (arg1, sizeof (void *));
      dir = *(char**) arg1;
      is_valid_vaddr (dir, sizeof (char*));
      is_valid_vaddr (dir, strlen(dir) + 1);

      f->eax = mkdir (dir);
      break;

    case SYS_READDIR:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;

      is_valid_vaddr (arg2, sizeof (void *));
      dir = *(char**) arg2;
      is_valid_vaddr (dir, sizeof (char*));
      is_valid_vaddr (dir, strlen(dir) + 1);

      f->eax = readdir (fd, dir);
      break;

    case SYS_ISDIR:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;
      f->eax = isdir (fd);
      break;

    case SYS_INUMBER:

      is_valid_vaddr (arg1, sizeof (int));
      fd = *(int*) arg1;
      f->eax = inumber (fd);
      break;

    default:
      break;
  }
}


/* Helper function to find the correct fd_elem struct from a 
   file descriptor. Returns a pointer to the fd_elem from the thread's
   fd_list. */
static struct fd_elem* 
find_fd_elem_by_fd (int fd)
{
  /* Iterate over thread's fd_list */
  struct list_elem *e;
    for (e = list_begin (&thread_current ()->fd_list); 
         e != list_end (&thread_current ()->fd_list); 
         e = list_next (e))
    {
      struct fd_elem *cur = list_entry (e, struct fd_elem, elem);
      if (cur->fd == fd)
      {
        return cur;
      }
    }
  return NULL;
}

/* Waits for a child process pid and retrieves the child's 
   exit status. */
int 
wait (tid_t pid)
{
  int val = process_wait (pid);
  return val;
}

/* Runs the executable cmd_line, passing any given arguments.
   Returns the new process's thread ID (tid) */
tid_t 
exec (const char *cmd_line)
{
  return process_execute (cmd_line);
}

/* Terminates the current user program, returning status to the 
   kernel or parent thread and freeing allocated resources. */
void 
exit (int status)
{
  struct thread* t = thread_current ();
  struct thread* parent = thread_current ()->parent;

  if (parent == NULL)
  {
    thread_exit ();
  }

  lock_acquire (&parent->thread_lock);

  /* Update the exit status in its associated child_info struct */
  for (struct child_info* ci = parent->children; ci != NULL; 
       ci = ci->next)
  {
    if (ci->tid == t->tid)
    {
      ci->exit_status = status;

      break;
    }
  }
  lock_release (&parent->thread_lock);
  /* Exit message */
  printf ("%s: exit(%d)\n", thread_current ()->name, status);
  thread_exit ();
}

/* Terminates Pintos */
void 
halt (void)
{
  shutdown_power_off ();
}

/* Deletes the file called file. 
   Returns true if successful, false otherwise */
bool
remove (const char *path)
{
    char final_name[NAME_MAX + 1];
    /* Parse path */
    struct dir *parent = parse_filepath (path, final_name);

    if (parent == NULL)
        return false;

    struct inode* to_remove = NULL;

    if (!dir_lookup (parent, final_name, &to_remove))
    {
      dir_close (parent);
      return false;
    }

    /* Never remove root */
    if (inode_get_inumber (to_remove) == ROOT_DIR_SECTOR)
    {
        inode_close (to_remove);
        dir_close (parent);
        return false;
    }

    /* Don't remove directories that are open, non-empty, or are 
    working directories of any process. */
    if (to_remove->is_dir)
    {
        if (!(to_remove->open_cnt <= 1
              && !is_working_dir (to_remove)
              && is_empty_dir (to_remove)))
        {
            inode_close (to_remove);
            dir_close (parent);
            return false;
        }
    }

    inode_close (to_remove);

    /* Remove the file from the directory */
    if (!dir_remove(parent, final_name))
    {
        dir_close(parent);
        return false;
    }
    dir_close(parent);
    return true;
}


/* Creates a new file with name file, initial_size bytes in size. 
   Returns true if successful, false otherwise. */
bool 
create (const char *name, unsigned initial_size) 
{
  char final_name[NAME_MAX + 1];

  /* Parse filepath */
  struct dir *parent = parse_filepath (name, final_name);
  if (parent == NULL)
  {
    return false;
  }

  block_sector_t inode_sector = 0;
  bool success = false;

  /* Try to create an inode for the file and add it to parent dir */
  if (free_map_allocate (1, &inode_sector)) 
    {
      if (inode_create (inode_sector, initial_size, false)) 
        {
          if (dir_add (parent, final_name, inode_sector)) 
              success = true;
          else 
            {
              struct inode *tmp = inode_open (inode_sector);
              if (tmp != NULL)
              {
                inode_remove (tmp);
                inode_close (tmp);
              }
            }
        } 
      else 
          free_map_release (inode_sector, 1); 
    }
  dir_close(parent);
  return success;
}


/* Returns the size, in bytes, of the file open as fd. */
int 
filesize (int fd)
{
  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f != NULL)
    return file_length (f->file);
  return 0;
}

/* Opens the file called file. 
   Returns a nonnegative file descriptor, 
   or -1 if the file could not be opened. */
int 
open (const char* filename)
{
  struct thread* t = thread_current ();

  int fd = t->next_fd;
  /* Check if open failed or if no more available file descriptors */
  if (fd > FD_MAX)
  {
    return -1;
  }

  /* Create fd_elem struct to insert into thread file list. */
  struct fd_elem* f = malloc (sizeof (struct fd_elem));
  
  if (f == NULL)
    return -1;

  char name[NAME_MAX + 1];

  /* Parse filepath */
  struct dir *parent = parse_filepath (filename, name);
  if (parent == NULL)
  {
    free(f);
    return -1;
  }

  struct file* open_file = NULL;
  struct dir* open_dir = NULL;

  struct inode* to_open = NULL; 

  /* Check if in parent directory */
  if (!dir_lookup (parent, name, &to_open))
  {
    dir_close (parent);
    free (f);
    return -1;
  }

  dir_close (parent);

  /* Open as directory if directory */
  if (to_open->is_dir > 0)
  {
    open_dir = dir_open (to_open);
    if (open_dir == NULL)
    {
      inode_close (to_open);
      free (f);
      return -1;
    }
  }
  /* Otherwise open as file */
  else 
  {
    open_file = file_open (to_open);
    if (open_file == NULL)
    {
      inode_close (to_open);
      free (f);
      return -1;
    }
  }

  f->fd = fd;
  f->file = open_file; 
  f->dir = open_dir;
  list_push_back (&t->fd_list, &f->elem);
  t->next_fd = fd + 1;
  return fd;
}

/* Reads size bytes from the file open as fd into buffer. 
  Returns the number of bytes actually read (0 at end of file), 
  or -1 if the file could not be read. */
int 
read (int fd, void* buffer, size_t size)
{
  /* FD 0 reads from keyboard using input_getc ()*/
    if (fd == STDIN_FILENO) {
      for (size_t i = 0; i < size; i++)
      {
        char *p = *(char**) buffer;
        uint8_t key = input_getc ();
        p[i] = key;
      }
      return size;
    }

    if (fd <= 1)
      exit (-1);
    
    struct fd_elem* f = find_fd_elem_by_fd (fd);

    if (f == NULL || f->file == NULL)
      exit (-1);
    
    void* buf = *(void**) buffer;

    /* Read 'size' bytes into 'buf' from 'file' */
    int bytes_read = file_read (f->file, buf, size);
    return bytes_read;
}

/* Writes size bytes from buffer to the open file fd. 
   Returns the number of bytes actually written. */
int 
write (int fd, const void *buffer, size_t size)
{
    /* FD 1 writes to console using putbuf(). */
    if (fd == STDOUT_FILENO) {
        const char *p = *(char**) buffer;
        size_t remaining = size;

        while (remaining > 0) {
            size_t chunk = (remaining < BUFFER_MAX ? remaining  
                            : BUFFER_MAX);
            putbuf (p, chunk);
            p += chunk;    
            remaining -= chunk;  
        }
        return size;
    } 

    if (fd <= 1)
      exit (-1);

    struct fd_elem* f = find_fd_elem_by_fd (fd);

    if (f == NULL || f->file == NULL)
      exit (-1);
    
    void* buf = *(void**) buffer;

    off_t bytes_written = file_write (f->file, buf, size);
    return bytes_written;
}

/* Changes the next byte to be read or written in open file fd 
  to position, expressed in bytes from the beginning of the file. */
void 
seek (int fd, size_t position)
{
  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f != NULL)
    file_seek (f->file, position);
}

/* Returns the position of the next byte to be read or written 
   in open file fd, expressed in bytes from the beginning of 
   the file. */ 
size_t
tell (int fd)
{
  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f == NULL)
    exit (-1);
  return file_tell (f->file);
}

/* Closes file descriptor fd. */
void  
close (int fd)
{
  if (fd <= 1)
    exit (-1);

  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f == NULL)
  {
    exit (-1);
  }
  file_close (f->file);
  dir_close (f->dir);
  list_remove (&f->elem);
  free (f);
}

/* Changes the current working directory of the process to DIR, 
which may be relative or absolute. Returns true if successful, 
false on failure. */

bool 
chdir (const char* dir)
{
  char dirname[NAME_MAX + 1];
  struct dir *parent = parse_filepath (dir, dirname);

  if (parent == NULL)
    return false;

  /* Ensure directory exists in parent */
  struct inode* inode = NULL;
  if (!dir_lookup (parent, dirname, &inode))
  {
    dir_close (parent);
    return false;
  }
  dir_close (parent);

  if (!inode->is_dir)
  {
    inode_close (inode);
    return false;
  }
  /* Open the new directory */
  struct dir* new = dir_open (inode);
  if (new != NULL)
  {
    /* Change working directory */
    dir_close (thread_current ()->dir);
    thread_current ()->dir = new;
    return true;
  }
  inode_close (inode);
  return false;
}

/* Creates the directory named dir, which may be relative or absolute.
Returns true if successful, false on failure. Fails if dir already 
exists or if any directory name in dir, besides the last, does not 
already exist. */
bool mkdir (const char* dir)
{
  char final_name[NAME_MAX + 1];

  struct dir *parent = parse_filepath (dir, final_name);
  if (parent == NULL)
    return false;

  block_sector_t new_sector = 0;
  bool success = false;
  block_sector_t parent_sector = inode_get_inumber (parent->inode);

  /* Try to allocate an inode for the directory, and add it to 
  parent directory. */
  if (free_map_allocate (1, &new_sector)) 
  {
    if (dir_create (new_sector, 16, parent_sector)) 
      {
        if (dir_add (parent, final_name, new_sector)) 
            success = true;
        else 
          {
            struct inode *tmp = inode_open (new_sector);
            if (tmp != NULL)
              {
                inode_remove (tmp);
                inode_close (tmp);
              }
          }
      } 
    else 
        free_map_release(new_sector, 1); 
  }
  dir_close(parent);
  return success;
}


/* Reads a directory entry from file descriptor fd, which must 
represent a directory. If successful, stores the null-terminated 
file name in NAME, and returns true. If no entries are 
left in the directory, returns false. */
bool 
readdir (int fd, char name[READDIR_MAX_LEN + 1])
{
  if (fd <= 1)
    exit (-1);

  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f == NULL || f->dir == NULL)
  {
    return false;
  }
  return dir_readdir (f->dir, name);
}

/* Returns true if fd represents a directory, 
false if it represents an ordinary file. */
bool 
isdir (int fd)
{
  if (fd <= 1)
    exit (-1);

  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f == NULL)
    return false;
  return f->dir != NULL;
}

/* Returns the inode number of the inode associated with fd, 
which may represent an ordinary file or a directory. */
int 
inumber (int fd)
{
  if (fd <= 1)
    exit (-1);

  struct fd_elem* f = find_fd_elem_by_fd (fd);
  if (f == NULL)
    return false;

  if (f->file != NULL)
    return f->file->inode->sector;
  if (f->dir != NULL)
    return f->dir->inode->sector;
  return -1;
}