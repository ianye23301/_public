#ifndef USERPROG_SYSCALL_H
#define USERPROG_SYSCALL_H
#include <stdio.h>



#define BUFFER_MAX  512

void syscall_init (void);
void is_valid_vaddr(const void *ptr, size_t length);
typedef int pid_t;


#endif /* userprog/syscall.h */
