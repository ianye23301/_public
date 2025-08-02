#include "threads/thread.h"
#include <debug.h>
#include <stddef.h>
#include <random.h>
#include <stdio.h>
#include <string.h>
#include "threads/flags.h"
#include "threads/interrupt.h"
#include "threads/intr-stubs.h"
#include "threads/palloc.h"
#include "threads/malloc.h"
#include "threads/switch.h"
#include "threads/synch.h"
#include "threads/vaddr.h"
#include "threads/fixed-point.h"
#include "devices/timer.h"
#include "filesys/directory.h"
#include "filesys/inode.h"


#ifdef USERPROG
#include "userprog/process.h"
#endif

/* Random value for struct thread's `magic' member.
   Used to detect stack overflow.  See the big comment at the top
   of thread.h for details. */
#define THREAD_MAGIC 0xcd6abf4b

/* List of processes in THREAD_READY state, that is, processes
   that are ready to run but not actually running. */
static struct list ready_list;

/* List of all processes.  Processes are added to this list
   when they are first scheduled and removed when they exit. */
static struct list all_list;

/* Multilevel queue list with index being the priority */ 
static struct list mlfqs [64];

static int ready_threads;
static fp17_14 load_avg;

/* Idle thread. */
static struct thread *idle_thread;

/* Initial thread, the thread running init.c:main(). */
static struct thread *initial_thread;

/* Lock used by allocate_tid(). */
static struct lock tid_lock;

/* Stack frame for kernel_thread(). */
struct kernel_thread_frame 
  {
    void *eip;                  /* Return address. */
    thread_func *function;      /* Function to call. */
    void *aux;                  /* Auxiliary data for function. */
  };

/* Statistics. */
static long long idle_ticks;    /* # of timer ticks spent idle. */
static long long kernel_ticks;  /* # of timer ticks in kernel threads. */
static long long user_ticks;    /* # of timer ticks in user programs. */

/* Scheduling. */
#define TIME_SLICE 4            /* # of timer ticks to give each thread. */
static unsigned thread_ticks;   /* # of timer ticks since last yield. */

/* If false (default), use round-robin scheduler.
   If true, use multi-level feedback queue scheduler.
   Controlled by kernel command-line option "-o mlfqs". */
bool thread_mlfqs;

/* 
Fractions used on every load_avg update
*/
static fp17_14 frac5960;
static fp17_14 frac0160;

static void kernel_thread (thread_func *, void *aux);
static void idle (void *aux UNUSED);
static struct thread *running_thread (void);
static struct thread *next_thread_to_run (void);
static void init_thread (struct thread *, const char *name, int priority);
static void *alloc_frame (struct thread *, size_t size);
static void schedule (void);
void thread_schedule_tail (struct thread *prev);
static tid_t allocate_tid (void);
static int calculate_prio_mlfqs (fp17_14 recent_cpu, int nice);
static fp17_14 calculate_recent_cpu (fp17_14 recent_cpu, int nice);
static void recalculate_prios (void);




/* Comparison function that allows a list to be sorted by 
descending priority. */
bool 
priority_less (const struct list_elem *a, const struct list_elem *b, 
               void *aux UNUSED)
{
  struct thread *a_thread = list_entry (a, struct thread, elem);
  struct thread *b_thread = list_entry (b, struct thread, elem);
  if (thread_mlfqs)
    return a_thread->priority > b_thread->priority;

  return a_thread->eff_priority > b_thread->eff_priority;
}



/* Helper function for advanced scheduler to return a thread with the 
highest priority. */
static struct thread *
find_highest_thread_mlfqs (void)
{
  for (int i = 63; i >= 0; i--)
    {
      if (!list_empty (&mlfqs[i]))
        return list_entry (list_pop_front (&mlfqs[i]), struct thread, elem);
    }
    return idle_thread;
}



/* Helper function for advanced scheduler to recalculate all 
thread priorities. Loops through all_list and places thread
in their correct list. */
void
recalculate_prios (void)
{
  struct list_elem *e;
    for (e = list_begin (&all_list); e != list_end (&all_list); 
         e = list_next (e))
    {
      struct thread *cur = list_entry (e, struct thread, allelem);
      int original_prio = cur->priority;
      cur->priority = calculate_prio_mlfqs (cur->recent_cpu, cur->nice);
      if (cur->status == THREAD_READY && original_prio != cur->priority)
      {
        list_remove (&cur->elem);
        list_push_back (&mlfqs[cur->priority], &cur->elem);
      }
    } 
}

/*Helper function to lookup thread by tid*/
struct thread* 
find_thread_by_tid (tid_t tid)
{
  struct list_elem *e;
    for (e = list_begin (&all_list); e != list_end (&all_list); 
         e = list_next (e))
    {
      struct thread *cur = list_entry (e, struct thread, allelem);
      if (cur->tid == tid)
      {
        return cur;
      }
    } 
  return NULL;
}




/* Helper function to calculate priority for advanced
scheduler using fp operations */
int 
calculate_prio_mlfqs (fp17_14 recent_cpu, int nice)
{
  fp17_14 PRI_MAX_fp = convert_int_to_fp (PRI_MAX);
  fp17_14 recent_cpu_term = div_fp_by_int (recent_cpu, 4);
  fp17_14 nice_term_fp = convert_int_to_fp (nice * 2);
  fp17_14 result_p1 = sub_fp_from_fp (recent_cpu_term, PRI_MAX_fp);
  fp17_14 result_fp = sub_fp_from_fp (nice_term_fp, result_p1);
  int result_int = convert_fp_to_int_truncate (result_fp);

  if (result_int > PRI_MAX)
    return PRI_MAX;
  if (result_int < 0)
    return 0;
  return result_int;
}

/* Helper function to calculate recent-cpu for advanced
  scheduler using fp operations */
fp17_14
calculate_recent_cpu (fp17_14 recent_cpu, int nice)
{
  fp17_14 load_avg_coef_num = mult_fp_int (load_avg, 2);
  fp17_14 load_avg_coef_denom = add_int_fp (mult_fp_int (load_avg, 2), 1);
  fp17_14 load_avg_coef = div_fp_by_fp (load_avg_coef_num, 
                                        load_avg_coef_denom);
  fp17_14 new_recent_cpu = add_int_fp 
                          (mult_fp_fp (load_avg_coef, recent_cpu), nice);

  return new_recent_cpu;
}

/* Initializes the threading system by transforming the code
   that's currently running into a thread.  This can't work in
   general and it is possible in this case only because loader.S
   was careful to put the bottom of the stack at a page boundary.

   Also initializes the run queue and the tid lock.

   After calling this function, be sure to initialize the page
   allocator before trying to create any threads with
   thread_create().

   It is not safe to call thread_current() until this function
   finishes. */
void
thread_init (void) 
{
  ASSERT (intr_get_level () == INTR_OFF);
  lock_init (&tid_lock);
  list_init (&ready_list);
  list_init (&all_list);

  if (thread_mlfqs)
  {
    for (int i = 0; i < 64; i++)
    {
      list_init (&mlfqs[i]);
    }
    
    ready_threads = 1;
    load_avg = 0;
    frac5960 = div_fp_by_fp (convert_int_to_fp (59), convert_int_to_fp (60));
    frac0160 = div_fp_by_fp (convert_int_to_fp (1), convert_int_to_fp (60));
  
  }

  /* Set up a thread structure for the running thread. */
  initial_thread = running_thread ();
  init_thread (initial_thread, "main", PRI_DEFAULT);
  initial_thread->status = THREAD_RUNNING;
  initial_thread->tid = allocate_tid ();
}

/* Starts preemptive thread scheduling by enabling interrupts.
   Also creates the idle thread. */
void
thread_start (void) 
{
  /* Create the idle thread. */
  struct semaphore idle_started;
  sema_init (&idle_started, 0);
  thread_create ("idle", PRI_MIN, idle, &idle_started);
  ready_threads--;
  /* Start preemptive thread scheduling. */
  intr_enable ();

  /* Wait for the idle thread to initialize idle_thread. */
  sema_down (&idle_started);
}


/* Called by the timer interrupt handler at each timer tick.
   Thus, this function runs in an external interrupt context. */
void
thread_tick (void) 
{
  struct thread *t = thread_current ();

    /* Update statistics. */
  if (t == idle_thread)
      idle_ticks++;
  #ifdef USERPROG
    else if (t->pagedir != NULL)
      user_ticks++;
  #endif
    else
      kernel_ticks++;

  if (++thread_ticks >= TIME_SLICE)
    intr_yield_on_return ();
  
  if (!thread_mlfqs)
    return;

  enum intr_level old_level = intr_disable ();

  /* Increments recent_cpu for the running thread, once per tick */

  if (t != idle_thread)
    t->recent_cpu = add_int_fp (t->recent_cpu, 1);

  /* Updates load_avg every second, alongside recent_cpu for every thread */
  if (timer_ticks () % TIMER_FREQ == 0)
  {
    fp17_14 load_avg_p1 = mult_fp_fp (frac5960, load_avg);
    fp17_14 load_avg_p2 =  mult_fp_int (frac0160, ready_threads);
    load_avg = add_fp_fp (load_avg_p1, load_avg_p2);

    struct list_elem *e;
    for (e = list_begin (&all_list); e != list_end (&all_list); 
         e = list_next (e))
    {
      struct thread *cur = list_entry (e, struct thread, allelem);
      cur->recent_cpu = calculate_recent_cpu (cur->recent_cpu, cur->nice);
    } 
  }

  /* Updates the running thread's priority every four ticks */

  if (timer_ticks () % TIME_SLICE == 0)
    t->priority = calculate_prio_mlfqs (t->recent_cpu, t->nice);

  intr_set_level(old_level);
}

/* Prints thread statistics. */
void
thread_print_stats (void) 
{
  printf ("Thread: %lld idle ticks, %lld kernel ticks, %lld user ticks\n",
          idle_ticks, kernel_ticks, user_ticks);
}

/* Creates a new kernel thread named NAME with the given initial
   PRIORITY, which executes FUNCTION passing AUX as the argument,
   and adds it to the ready queue.  Returns the thread identifier
   for the new thread, or TID_ERROR if creation fails.

   If thread_start() has been called, then the new thread may be
   scheduled before thread_create() returns.  It could even exit
   before thread_create() returns.  Contrariwise, the original
   thread may run for any amount of time before the new thread is
   scheduled.  Use a semaphore or some other form of
   synchronization if you need to ensure ordering.

   The code provided sets the new thread's `priority' member to
   PRIORITY, but no actual priority scheduling is implemented.
   Priority scheduling is the goal of Problem 1-3. */
tid_t
thread_create (const char *name, int priority,
               thread_func *function, void *aux) 
{
  struct thread *t;
  struct kernel_thread_frame *kf;
  struct switch_entry_frame *ef;
  struct switch_threads_frame *sf;
  tid_t tid;

  ASSERT (function != NULL);

  /* Allocate thread. */
  t = palloc_get_page (PAL_ZERO);
  if (t == NULL)
    return TID_ERROR;

  /* Initialize thread. */
  init_thread (t, name, priority);
  tid = t->tid = allocate_tid ();

  /* Stack frame for kernel_thread(). */
  kf = alloc_frame (t, sizeof *kf);
  kf->eip = NULL;
  kf->function = function;
  kf->aux = aux;

  /* Stack frame for switch_entry(). */
  ef = alloc_frame (t, sizeof *ef);
  ef->eip = (void (*) (void)) kernel_thread;

  /* Stack frame for switch_threads(). */
  sf = alloc_frame (t, sizeof *sf);
  sf->eip = switch_entry;
  sf->ebp = 0;

  /* Add to run queue. */
  thread_unblock (t);

  if (thread_mlfqs) {
    if (t->priority > thread_current ()->priority)
      thread_yield ();
  }
  if (t->eff_priority > thread_current ()->eff_priority)
    thread_yield ();
  
  return tid;
}

/* Puts the current thread to sleep.  It will not be scheduled
   again until awoken by thread_unblock().

   This function must be called with interrupts turned off.  It
   is usually a better idea to use one of the synchronization
   primitives in synch.h. */
void
thread_block (void) 
{
  ASSERT (!intr_context ());
  ASSERT (intr_get_level () == INTR_OFF);
  thread_current ()->status = THREAD_BLOCKED;
  schedule ();
}

/* Transitions a blocked thread T to the ready-to-run state.
   This is an error if T is not blocked.  (Use thread_yield() to
   make the running thread ready.)

   This function does not preempt the running thread.  This can
   be important: if the caller had disabled interrupts itself,
   it may expect that it can atomically unblock a thread and
   update other data. */
void
thread_unblock (struct thread *t) 
{
  enum intr_level old_level;

  ASSERT (is_thread (t));

  old_level = intr_disable ();
  ASSERT (t->status == THREAD_BLOCKED);
  if (thread_mlfqs)
  {
    ready_threads++;
    list_push_back (&mlfqs[t->priority], &t->elem);
  } 
  else
    list_insert_ordered (&ready_list, &t->elem, priority_less, NULL);
  t->status = THREAD_READY;
  intr_set_level (old_level);
}

/* Returns the name of the running thread. */
const char *
thread_name (void) 
{
  return thread_current ()->name;
}

/* Returns the running thread.
   This is running_thread() plus a couple of sanity checks.
   See the big comment at the top of thread.h for details. */
struct thread *
thread_current (void) 
{
  struct thread *t = running_thread ();
  
  /* Make sure T is really a thread.
     If either of these assertions fire, then your thread may
     have overflowed its stack.  Each thread has less than 4 kB
     of stack, so a few big automatic arrays or moderate
     recursion can cause stack overflow. */
  ASSERT (is_thread (t));
  ASSERT (t->status == THREAD_RUNNING);

  return t;
}

/* Returns the running thread's tid. */
tid_t
thread_tid (void) 
{
  return thread_current ()->tid;
}

/* Deschedules the current thread and destroys it.  Never
   returns to the caller. Frees all allocated resources owned by the 
   thread, and wakes up the parent waiting for it */
void
thread_exit (void) 
{
  ASSERT (!intr_context ());

#ifdef USERPROG
  struct thread* t = thread_current ();

  /* Find associated child_info */
  struct child_info* child_info = NULL;
  for (struct child_info* ci = t->parent->children; ci != NULL; 
       ci = ci->next)
  {
    if (ci->t->tid == t->tid)
    {
      child_info = ci;
      break;
    }
  }
  lock_acquire (&t->thread_lock); 

  if (child_info != NULL)
  {
    /* Wake up waiting parent process. */
    sema_up (&child_info->child_sema);
  }
  /* Free own list of child_info structs. */
  struct child_info *child_ci = t->children;
  while (child_ci != NULL) {
    struct child_info *next = child_ci->next;
    free (child_ci);
    child_ci = next;
  }
  t->children = NULL;
  process_exit ();
  lock_release (&t->thread_lock);
#endif

  /* Remove thread from all threads list, set our status to dying,
     and schedule another process.  That process will destroy us
     when it calls thread_schedule_tail(). */

  intr_disable ();
  list_remove (&thread_current ()->allelem);
  thread_current ()->status = THREAD_DYING;
  schedule ();
  NOT_REACHED ();
}

/* Yields the CPU.  The current thread is not put to sleep and
   may be scheduled again immediately at the scheduler's whim. */
void
thread_yield (void) 
{
  struct thread *cur = thread_current ();
  enum intr_level old_level;
  
  ASSERT (!intr_context ());

  old_level = intr_disable ();
  if (cur != idle_thread) 
  {
    if (thread_mlfqs)
    {
      list_push_back (&mlfqs[cur->priority], &cur->elem);
    }
    else 
    {
      list_insert_ordered (&ready_list, &cur->elem, priority_less, NULL);
    }
  }
  cur->status = THREAD_READY;
  schedule ();
  intr_set_level (old_level);
}

/* Invoke function 'func' on all threads, passing along 'aux'.
   This function must be called with interrupts off. */
void
thread_foreach (thread_action_func *func, void *aux)
{
  struct list_elem *e;

  ASSERT (intr_get_level () == INTR_OFF);

  for (e = list_begin (&all_list); e != list_end (&all_list);
       e = list_next (e))
    {
      struct thread *t = list_entry (e, struct thread, allelem);
      func (t, aux);
    }
}

/* Sets the current thread's priority to NEW_PRIORITY. Also handles
   effective priority update and its effect on donations. */
void
thread_set_priority (int new_priority)
{
  if (thread_mlfqs)
    return;
  
  enum intr_level old_level = intr_disable ();

  struct thread *cur_thread = thread_current ();
  cur_thread->priority = new_priority;

  /* If the current thread has a donated priority, we compare
     the new priority to it, and set effective priority to the 
     maximum of the two. */

  if (!list_empty (&cur_thread->donation_list))
  {
    struct list_elem *donor_head = list_front (&cur_thread->donation_list);

    ASSERT (donor_head != NULL);

    int max_donor = list_entry (donor_head, struct thread, donee_elem)
                                ->eff_priority;

    if (new_priority>max_donor) 
      cur_thread->eff_priority = new_priority;
    else
      cur_thread->eff_priority = max_donor;
  }
  else 
    cur_thread->eff_priority = new_priority;

  ASSERT (cur_thread->priority <= cur_thread->eff_priority);
  
  struct thread *donee_thread = cur_thread->donee;

  /* Resort the donee's donation list, if applicable */
  if (donee_thread != NULL)
  {
    ASSERT (!list_empty (&donee_thread->donation_list));
    list_sort ((&donee_thread->donation_list), priority_less, NULL);
  }

  intr_set_level (old_level);

  /* Yield if our running thread is no longer the highest priority */
  if (!list_empty (&ready_list))
  {
    struct thread *highest_ready = list_entry (list_front (&ready_list), 
                                               struct thread, elem);
    if (cur_thread->eff_priority < highest_ready->eff_priority)
      thread_yield ();
  }
}

/* Returns the current thread's priority. */
int
thread_get_priority (void) 
{
  if (thread_mlfqs)
    return thread_current ()->priority;
  return thread_current ()->eff_priority;
}

/* Sets the current thread's nice value to NICE. */
void
thread_set_nice (int nice) 
{
  enum intr_level old_level = intr_disable ();
  struct thread *t = thread_current ();
  t->nice = nice;
  t->priority = calculate_prio_mlfqs (t->recent_cpu, t->nice); 
  intr_set_level (old_level);
  thread_yield ();
}

/* Returns the current thread's nice value. */
int
thread_get_nice (void) 
{
  return thread_current ()->nice;
}

/* Returns 100 times the system load average. */
int
thread_get_load_avg (void) 
{
  return convert_fp_to_int_round (mult_fp_int (load_avg, 100));
}

/* Returns 100 times the current thread's recent_cpu value. */
int
thread_get_recent_cpu (void) 
{
  return convert_fp_to_int_truncate (mult_fp_int 
         (thread_current ()->recent_cpu,100));
}

/* Idle thread.  Executes when no other thread is ready to run.

   The idle thread is initially put on the ready list by
   thread_start().  It will be scheduled once initially, at which
   point it initializes idle_thread, "up"s the semaphore passed
   to it to enable thread_start() to continue, and immediately
   blocks.  After that, the idle thread never appears in the
   ready list.  It is returned by next_thread_to_run() as a
   special case when the ready list is empty. */
static void
idle (void *idle_started_ UNUSED) 
{
  struct semaphore *idle_started = idle_started_;
  idle_thread = thread_current ();
  sema_up (idle_started);

  for (;;) 
    {
      /* Let someone else run. */
      intr_disable ();
      thread_block ();

      /* Re-enable interrupts and wait for the next one.

         The `sti' instruction disables interrupts until the
         completion of the next instruction, so these two
         instructions are executed atomically.  This atomicity is
         important; otherwise, an interrupt could be handled
         between re-enabling interrupts and waiting for the next
         one to occur, wasting as much as one clock tick worth of
         time.

         See [IA32-v2a] "HLT", [IA32-v2b] "STI", and [IA32-v3a]
         7.11.1 "HLT Instruction". */
      asm volatile ("sti; hlt" : : : "memory");
    }
}

/* Function used as the basis for a kernel thread. */
static void
kernel_thread (thread_func *function, void *aux) 
{
  ASSERT (function != NULL);

  intr_enable ();       /* The scheduler runs with interrupts off. */
  function (aux);       /* Execute the thread function. */
  thread_exit ();       /* If function() returns, kill the thread. */
}

/* Returns the running thread. */
struct thread *
running_thread (void) 
{
  uint32_t *esp;

  /* Copy the CPU's stack pointer into `esp', and then round that
     down to the start of a page.  Because `struct thread' is
     always at the beginning of a page and the stack pointer is
     somewhere in the middle, this locates the curent thread. */
  asm ("mov %%esp, %0" : "=g" (esp));
  return pg_round_down (esp);
}

/* Returns true if T appears to point to a valid thread. */
bool
is_thread (struct thread *t)
{
  return t != NULL && t->magic == THREAD_MAGIC;
}


/* Does basic initialization of T as a blocked thread named
   NAME. */
static void
init_thread (struct thread *t, const char *name, int priority)
{
  enum intr_level old_level;

  ASSERT (t != NULL);
  ASSERT (PRI_MIN <= priority && priority <= PRI_MAX);
  ASSERT (name != NULL);

  memset (t, 0, sizeof *t);
  t->status = THREAD_BLOCKED;
  strlcpy (t->name, name, sizeof t->name);
  t->stack = (uint8_t *) t + PGSIZE;
  t->nice = is_thread (running_thread ()) ? running_thread ()->nice : 0;
  t->recent_cpu = is_thread (running_thread ()) 
                  ? running_thread ()->recent_cpu : 0;
  lock_init (&t->thread_lock);

  if (thread_mlfqs)
    t->priority = calculate_prio_mlfqs (t->recent_cpu, t->nice);

  else 
  {
    list_init (&t->donation_list);
    t->priority = priority;
    t->eff_priority = priority;
  }

  /* Intialize data for process threads */
  #ifdef USERPROG
  list_init(&t->fd_list);
  t->next_fd = 2;
  t->parent = running_thread ();
  t->children = NULL;
  sema_init (&t->load_sema, 0);
  #endif
    
    
  t->magic = THREAD_MAGIC;
  
  old_level = intr_disable ();
  list_push_back (&all_list, &t->allelem);
  intr_set_level (old_level);
}

/* Allocates a SIZE-byte frame at the top of thread T's stack and
   returns a pointer to the frame's base. */
static void *
alloc_frame (struct thread *t, size_t size) 
{
  /* Stack data is always allocated in word-size units. */
  ASSERT (is_thread (t));
  ASSERT (size % sizeof (uint32_t) == 0);

  t->stack -= size;
  return t->stack;
}

/* Chooses and returns the next thread to be scheduled.  Should
   return a thread from the run queue, unless the run queue is
   empty.  (If the running thread can continue running, then it
   will be in the run queue.)  If the run queue is empty, return
   idle_thread. */ 

static struct thread *
next_thread_to_run (void) 
{
  if (thread_mlfqs)
  {
    recalculate_prios ();
    return find_highest_thread_mlfqs ();
  }
  else 
  {
    if (list_empty (&ready_list))
      return idle_thread;
    else
      return list_entry (list_pop_front (&ready_list), struct thread, elem);
  }
}

/* Completes a thread switch by activating the new thread's page
   tables, and, if the previous thread is dying, destroying it.

   At this function's invocation, we just switched from thread
   PREV, the new thread is already running, and interrupts are
   still disabled.  This function is normally invoked by
   thread_schedule() as its final action before returning, but
   the first time a thread is scheduled it is called by
   switch_entry() (see switch.S).

   It's not safe to call printf() until the thread switch is
   complete.  In practice that means that printf()s should be
   added at the end of the function.

   After this function and its caller returns, the thread switch
   is complete. */
void
thread_schedule_tail (struct thread *prev)
{
  struct thread *cur = running_thread ();
  
  ASSERT (intr_get_level () == INTR_OFF);

  /* Mark us as running. */
  cur->status = THREAD_RUNNING;

  /* Start new time slice. */
  thread_ticks = 0;

#ifdef USERPROG
  /* Activate the new address space. */
  process_activate ();
#endif

  /* If the thread we switched from is dying, destroy its struct
     thread.  This must happen late so that thread_exit() doesn't
     pull out the rug under itself.  (We don't free
     initial_thread because its memory was not obtained via
     palloc().) */
  if (prev != NULL && prev->status == THREAD_DYING && prev != initial_thread) 
    {
      ASSERT (prev != cur);
      palloc_free_page (prev);
    }
}

/* Schedules a new process.  At entry, interrupts must be off and
   the running process's state must have been changed from
   running to some other state.  This function finds another
   thread to run and switches to it.

   It's not safe to call printf() until thread_schedule_tail()
   has completed. */
static void
schedule (void) 
{
  struct thread *cur = running_thread ();
  struct thread *next = next_thread_to_run ();
  struct thread *prev = NULL;

  ASSERT (intr_get_level () == INTR_OFF);
  ASSERT (cur->status != THREAD_RUNNING);
  ASSERT (is_thread (next));

  if (thread_mlfqs && cur != idle_thread && cur->status != THREAD_READY) 
    ready_threads--;

  if (cur != next)
    prev = switch_threads (cur, next);
   
  
  thread_schedule_tail (prev);
}

/* Returns a tid to use for a new thread. */
static tid_t
allocate_tid (void) 
{
  static tid_t next_tid = 1;
  tid_t tid;

  lock_acquire (&tid_lock);
  tid = next_tid++;
  lock_release (&tid_lock);

  return tid;
}

/* Offset of `stack' member within `struct thread'.
   Used by switch.S, which can't figure it out on its own. */
uint32_t thread_stack_ofs = offsetof (struct thread, stack);


bool 
is_working_dir (struct inode *inode) 
{
  if (inode == NULL)
    return false;

  block_sector_t target_sector = inode_get_inumber(inode);

  for (struct list_elem *e = list_begin(&all_list);
       e != list_end(&all_list);
       e = list_next(e))
    {
      struct thread *cur = list_entry(e, struct thread, allelem);
      if (cur->dir != NULL) 
        {
          block_sector_t cwd_sector = 
              inode_get_inumber(cur->dir->inode);
          if (cwd_sector == target_sector)
            return true;
        }
    }
  return false;
}
