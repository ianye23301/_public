#ifndef FILESYS_CACHE_H
#define FILESYS_CACHE_H

#include "devices/block.h"
#include <stdbool.h>


struct cache_entry;

void cache_init (void);

void cache_read (block_sector_t, void *, int, int); 
void cache_write (block_sector_t, const void *, int, int);
int cache_lookup (block_sector_t);
int cache_evict (block_sector_t*);
void cache_flush (bool shutdown);



#endif