#include "cache.h"
#include <stdio.h>
#include <string.h>
#include "filesys.h"
#include "threads/thread.h"
#include <threads/malloc.h>
#include "devices/timer.h"

#define CACHE_SIZE 64
#define MAX_READ_AHEAD_QUEUE 128  /* Limit queue to prevent unbounded growth */
#define UNINITIALIZED_SECTOR ((uint32_t)(-1))

struct cache_entry {
    bool valid;             /* Whether cache entry is occupied or not */
    bool accessed;          /* For clock algorithm */
    bool dirty;             /* Whether cache entry has been edited */
    bool loading;           /* For synchronizing writing back dirty blocks */
    int pins;               /* Prevent eviction of blocks being used */

    block_sector_t sector;
    char buffer[BLOCK_SECTOR_SIZE];
    struct sharedlk sl;     /* Protects buffer content */
    struct lock metadata;   /* Protects cache entry metadata */
    struct condition load_done; /* signal loading has been set to false */
};

struct read_ahead_entry {
    block_sector_t sector;
    struct list_elem elem;
};

struct semaphore read_ahead_sema;   /* Signal read-ahead thread */
struct lock read_ahead_lock;        /* Protect read_ahead_list */
struct list read_ahead_list;        /* Queue of sectors to read ahead */
static size_t read_ahead_queue_size = 0;  /* Track queue size */ 

static struct cache_entry cache[CACHE_SIZE];
static size_t hand = -1;            /* hand for clock eviction */
struct lock hand_lock;              /* protects hand */
struct lock insert_lock;            /* prevents double reads into cache */

void read_ahead(void *aux UNUSED);
void periodic_flush (void *aux UNUSED);
void do_block_io (block_sector_t old_sector, block_sector_t sector, 
                    int idx, bool is_read);


/* Initializes the cache, should be called before using inodes */
void
cache_init (void) 
{
    lock_init (&insert_lock);
    lock_init (&hand_lock);
    for (int i = 0; i < CACHE_SIZE; i++)
    {
        cache[i].valid = false;
        cache[i].accessed = false;
        cache[i].dirty = false;
        cache[i].sector = UNINITIALIZED_SECTOR;
        cache[i].pins = 0;
        cache[i].loading = false;
        sharedlk_init(&cache[i].sl);
        lock_init(&cache[i].metadata);
        cond_init(&cache[i].load_done);
    }

    thread_create ("period flush", PRI_DEFAULT, periodic_flush, NULL);

    list_init (&read_ahead_list);
    sema_init (&read_ahead_sema, 0);
    lock_init (&read_ahead_lock);
    read_ahead_queue_size = 0;  // Initialize queue size
    thread_create ("read ahead", PRI_DEFAULT, read_ahead, NULL);
}



/* Do the necessary disk I/O (writeback of old_sector, or fill for a read, or
   clear 'loading' for a write).  Caller does NOT hold any lock on cache[idx]
   when calling this.  We will acquire metadata, then (if needed) acquire
   exclusive sl to protect the buffer through I/O, then release metadata
   so other cache ops can proceed in parallel. */
void
do_block_io (block_sector_t old_sector, block_sector_t sector, 
            int idx, bool is_read) 
{
    lock_acquire (&cache[idx].metadata);

    if (old_sector != UNINITIALIZED_SECTOR) 
    {
        acquire_exclusive (&cache[idx].sl);
        block_write (fs_device, old_sector, cache[idx].buffer);
        release_exclusive(&cache[idx].sl);

    }

    /* If this is a read operation, possibly do the block_read (miss path). */
    if (is_read) 
    {
        if (cache[idx].loading) 
        {
            acquire_exclusive (&cache[idx].sl);
            lock_release (&cache[idx].metadata);

            block_read (fs_device, sector, cache[idx].buffer);

            release_exclusive (&cache[idx].sl);

            lock_acquire (&cache[idx].metadata);
            cache[idx].loading = false;
            cond_broadcast (&cache[idx].load_done, &cache[idx].metadata);
        }
        lock_release (&cache[idx].metadata);
    }
    else 
    {
        if (cache[idx].loading) 
        {
            cache[idx].loading = false;
            cond_broadcast (&cache[idx].load_done, &cache[idx].metadata);
        }
        lock_release (&cache[idx].metadata);
    }
}



/* Read size bytes at ofs offset from sector to buffer using the cache */
void
cache_read (block_sector_t sector, void *buffer, int ofs, int size)
{
    // SECTION 1: takes in old_sector pointer, sector, returns idx
    lock_acquire (&insert_lock); // serialize only miss→evict→pin,loading

    block_sector_t old_sector = UNINITIALIZED_SECTOR;
    int idx = cache_lookup (sector); // idx gets pinned in here if found
    if (idx == -1) 
    {
        idx = cache_evict (&old_sector); // idx also gets pinned here 
        lock_acquire (&cache[idx].metadata); 
        cache[idx].valid = true;
        cache[idx].dirty = false;
        cache[idx].sector = sector;
        cache[idx].loading = true;
        lock_release (&cache[idx].metadata);
    }
    lock_release (&insert_lock);

    // SECTION 2: takes in old sector, new sector, idx, returns nothing        
    do_block_io (old_sector, sector, idx, true);
        
    acquire_shared (&cache[idx].sl);

    memcpy (buffer, cache[idx].buffer + ofs, size);

    release_shared (&cache[idx].sl);


    lock_acquire (&cache[idx].metadata);
    cache[idx].accessed = true;
    ASSERT (cache[idx].pins > 0);
    cache[idx].pins--;
    lock_release (&cache[idx].metadata);


    // Read-ahead with queue management and bounds checking
    block_sector_t next_sector = sector + 1;
    
    // Bounds check: ensure next sector is valid
    if (next_sector < block_size (fs_device)) 
    {
        // Wait until we have space in the queue
        while (true) 
        {
            lock_acquire(&read_ahead_lock);
            
            // Check if queue has space
            if (read_ahead_queue_size < MAX_READ_AHEAD_QUEUE) 
            {
                // Check if this sector is already in the queue
                bool already_queued = false;
                struct list_elem *e;
                for (e = list_begin (&read_ahead_list); 
                    e != list_end (&read_ahead_list); 
                    e = list_next (e)) 
                {
                    struct read_ahead_entry *entry = list_entry (e, 
                                                struct read_ahead_entry, elem);
                    if (entry->sector == next_sector) 
                    {
                        already_queued = true;
                        break;
                    }
                }
                
                if (!already_queued) 
                {
                    struct read_ahead_entry *ra_entry = malloc(sizeof(*ra_entry));
                    if (ra_entry != NULL) 
                    {
                        ra_entry->sector = next_sector;
                        list_push_back (&read_ahead_list, &ra_entry->elem);
                        read_ahead_queue_size++;
                        sema_up (&read_ahead_sema);
                    }
                }
                
                lock_release (&read_ahead_lock);
                break;  // Successfully added or already queued, exit loop
            }
            
            lock_release (&read_ahead_lock);
            // Queue is full, yield to let read-ahead thread make progress
            thread_yield ();
        }
    }
}



/*  When a block has been read into cache, we preemptively read in the 
    sequentially next sector. This function is only called by the "read ahead" 
    thread. */
void
read_ahead(void *aux UNUSED)
{
    while(true){
        sema_down (&read_ahead_sema);

        lock_acquire (&read_ahead_lock);
        if (list_empty (&read_ahead_list)) {
            lock_release (&read_ahead_lock);
            continue;
        }
        struct read_ahead_entry *e = list_entry(list_pop_front(&read_ahead_list), 
                                                struct read_ahead_entry, elem);
        read_ahead_queue_size--;
        lock_release (&read_ahead_lock);

        // Bounds checking before processing
        if (e->sector >= block_size (fs_device)) {
            free (e);
            continue;
        }

        lock_acquire (&insert_lock); // serialize only miss→evict→pin,loading

        block_sector_t old_sector = UNINITIALIZED_SECTOR;
        int idx = cache_lookup (e->sector); // idx gets pinned in here if found
        if (idx == -1) 
        {
            idx = cache_evict (&old_sector); // idx also gets pinned here 
            lock_acquire (&cache[idx].metadata); 
            cache[idx].valid = true;
            cache[idx].dirty = false;
            cache[idx].sector = e->sector;
            cache[idx].loading = true;
            lock_release (&cache[idx].metadata);
        }
        lock_release (&insert_lock);

        do_block_io (old_sector, e->sector, idx, true);

        lock_acquire (&cache[idx].metadata);
        cache[idx].pins--;
        lock_release (&cache[idx].metadata);

        free (e);
    }
}



/* Write size bytes at ofs offset from buffer to sector using the cache */
void
cache_write (block_sector_t sector, const void *buffer, int ofs, int size)
{
    lock_acquire (&insert_lock); // serialize only miss→evict→pin,loading

    block_sector_t old_sector = UNINITIALIZED_SECTOR;
    int idx = cache_lookup (sector); // idx gets pinned in here if found
    if (idx == -1) 
    {
        idx = cache_evict (&old_sector); // idx also gets pinned here 
        lock_acquire(&cache[idx].metadata); 
        cache[idx].valid = true;
        cache[idx].dirty = false;
        cache[idx].sector = sector;
        cache[idx].loading = true;
        lock_release(&cache[idx].metadata);
    }
    lock_release (&insert_lock);

    // For partial writes, need to read existing data first
    bool need_read = (ofs > 0 || size < BLOCK_SECTOR_SIZE);        
    do_block_io (old_sector, sector, idx, need_read);

    acquire_exclusive (&cache[idx].sl);

    memcpy (cache[idx].buffer + ofs, buffer, size);
       
    release_exclusive (&cache[idx].sl);


    lock_acquire (&cache[idx].metadata);
    cache[idx].accessed = true;
    cache[idx].dirty = true;
    cache[idx].pins--;
    lock_release (&cache[idx].metadata);
    
}



/*  Helper function to find a sector in cache, returning -1 if not found. 
    Allows for parallel lookup by skipping and then coming back to cache lines 
    that are currently in use. */
int
cache_lookup (block_sector_t sector)
{
    bool saw_busy = true;

    while (saw_busy) {

        saw_busy = false;
        for (int i = 0; i < CACHE_SIZE; i++) {
            /* Skip if this entry is under I/O or held by another thread */
            if (!lock_try_acquire (&cache[i].metadata)) {
                saw_busy = true;
                continue;
            }

            if (cache[i].valid && cache[i].sector == sector) {
                /* Wait for any in-flight load to finish */
                while (cache[i].loading) {
                    cond_wait (&cache[i].load_done, &cache[i].metadata);
                }

                /* Pin, mark accessed, and return the slot */
                cache[i].accessed = true;
                cache[i].pins++;
                lock_release (&cache[i].metadata);
                return i;
            }

            lock_release (&cache[i].metadata);
        }
        /* If any slot was busy, give them a chance to finish I/O */
        if (saw_busy)
            thread_yield ();
    } 

    return -1;
}



/* Evicts a sector using the clock algorithm, returning the index of the newly 
    available cache line and passes the evicted sector back through the 
    old_sector pointer.*/
int cache_evict (block_sector_t* old_sector)
{
    lock_acquire (&hand_lock);

    while (true) 
    {
        hand = (hand + 1) % CACHE_SIZE;

        lock_acquire (&cache[hand].metadata); // always acquire metadata lock

        if (cache[hand].pins > 0 || cache[hand].loading)
        {
            lock_release (&cache[hand].metadata);
            continue;
        }

        if (!cache[hand].valid) 
        {
            cache[hand].accessed = false;     // reset just in case
            cache[hand].dirty = false;
            cache[hand].pins++;
                        cache[hand].loading = true;

            lock_release (&cache[hand].metadata);
            lock_release (&hand_lock);
            return hand;
        }
        if (!cache[hand].accessed)
        {
            if (cache[hand].dirty)
            {
                *old_sector = cache[hand].sector;
            }
            cache[hand].valid = false;
            cache[hand].accessed = false;
            cache[hand].dirty = false;
            cache[hand].pins++;
                        cache[hand].loading = true;

            lock_release (&cache[hand].metadata);
            lock_release (&hand_lock);
            return hand;
        }
        else 
        {
            cache[hand].accessed = false;
            lock_release (&cache[hand].metadata);
        }
    }
}



/* Write-behind flush of cache to disk. If shutdown is not true, cache entries
    in use are skipped. If shutdown is true, the function does not return 
    until all busy cache entries finish and are fully written back to disk. */
void
cache_flush (bool shutdown)
{
  /* 1) One‐off pass: flush every entry that is idle right now. */
  for (int i = 0; i < CACHE_SIZE; i++) 
  {
    lock_acquire (&cache[i].metadata);

    /* Only flush if: valid, dirty, not in use (no pins, not loading) */
    if (cache[i].valid
        && cache[i].dirty
        && cache[i].pins    == 0
        && cache[i].loading == false)
    {
      /* Protect buffer[] from concurrent readers/writers */
      acquire_exclusive (&cache[i].sl);
      block_write (fs_device, cache[i].sector, cache[i].buffer);
      release_exclusive (&cache[i].sl);

      cache[i].dirty = false;
    }

    lock_release (&cache[i].metadata);
  }

  /* 2) If this is the *shutdown* path, keep going until nothing dirty remains. */
  if (shutdown)
  {
    while (true)
    {
      bool done = true;

      for (int i = 0; i < CACHE_SIZE; i++)
      {
        lock_acquire (&cache[i].metadata);

        if (!cache[i].valid || !cache[i].dirty)
        {
          /* clean or unused; nothing to do */
          lock_release (&cache[i].metadata);
          continue;
        }

        if (cache[i].pins > 0 || cache[i].loading)
        {
          /* still in use—needs another pass */
          done = false;
          lock_release (&cache[i].metadata);
          continue;
        }

        /* unpinned, not loading, but still dirty → flush it now */
        acquire_exclusive (&cache[i].sl);
        /* release metadata so other slots can proceed in parallel */
        lock_release (&cache[i].metadata);

        block_write (fs_device, cache[i].sector, cache[i].buffer);

        release_exclusive (&cache[i].sl);

        /* reacquire metadata to clear dirty flag */
        lock_acquire (&cache[i].metadata);
        cache[i].dirty = false;
        lock_release (&cache[i].metadata);

        /* we did work, so another scan is needed to catch new frees */
        done = false;
      }

      if (done)
        break;

      /* Let any threads still holding pins/loading drop them */
      thread_yield ();
    }
  }
}



/* Flushes the cache back to disk every 30 seconds, called by the "periodic
    flush" helper thread. */
void periodic_flush (void *aux UNUSED)
{
    while (true)
    {
        timer_sleep (TIMER_FREQ * 30);
        cache_flush (false);
    }
}