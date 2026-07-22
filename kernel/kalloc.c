// Physical memory allocator, for user processes,
// kernel stacks, page-table pages,
// and pipe buffers. Allocates whole 4096-byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "spinlock.h"
#include "riscv.h"
#include "defs.h"

void freerange(void *pa_start, void *pa_end);

extern char end[]; // first address after kernel.
                   // defined by kernel.ld.

struct run {
  struct run *next;
};

struct {
  struct spinlock lock;
  struct run *freelist;
} kmem;

void
kinit()
{
  initlock(&kmem.lock, "kmem");
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE)
    kfree(p);
}

// Free the page of physical memory pointed at by pa,
// which normally should have been returned by a
// call to kalloc().  (The exception is when
// initializing the allocator; see kinit above.)
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP){
 // printf("DEBUG panic kfree: invalid pa=0x%lx, end=0x%lx, PHYSTOP=0x%lx\n", 
  //         (uint64)pa, (uint64)end, PHYSTOP); 
    panic("kfree");
  }
  // Fill with junk to catch dangling refs.
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}

// Allocate one 4096-byte page of physical memory.
// Returns a pointer that the kernel can use.
// Returns 0 if the memory cannot be allocated.
void *
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r)
    kmem.freelist = r->next;
  release(&kmem.lock);

  if(r)
    memset((char*)r, 5, PGSIZE); // fill with junk
  return (void*)r;
}


static char megapool[MEGA_MAX][MEGASIZE] __attribute__((aligned(MEGASIZE)));
//static int megaused[MEGA_MAX] = {0};

// 🚨 导出一个辅助函数，用来判断物理地址是否属于超级页池
int
is_megapool_pa(uint64 pa)
{
  uint64 start = (uint64)megapool;
  uint64 end = start + MEGA_MAX * MEGASIZE;
  return (pa >= start && pa < end);
}

// kernel/kalloc.c

#define MEGA_MAX 8
// 假设 MEGASIZE 为 2MB (0x200000)

struct {
  struct spinlock lock;
  int used[MEGA_MAX];         // 1 表示分配，0 表示空闲
  int ref_subpages[MEGA_MAX]; // 🚨 新增：记录拆解后被使用的 4KB 小页数量 (初始为 512)
} megapool_mgr;

void*
superalloc(void)
{
  acquire(&megapool_mgr.lock);
  for(int i = 0; i < MEGA_MAX; i++){
    if(!megapool_mgr.used[i]){
      megapool_mgr.used[i] = 1;
      megapool_mgr.ref_subpages[i] = 0; // ✅ 完整大页模式，子页引用计数初始化为 0
      release(&megapool_mgr.lock);
      
      void *p = (void*)megapool[i];
      memset(p, 0, MEGASIZE);
      return p;
    }
  }
  release(&megapool_mgr.lock);
 // printf("DEBUG: superalloc OUT OF MEMORY!\n");
  return 0;
}

// 释放整块未拆解的 2MB 大页
void
superfree(void *pa)
{
  acquire(&megapool_mgr.lock);
  int idx = ((uint64)pa - (uint64)megapool) / MEGASIZE;
  if(idx >= 0 && idx < MEGA_MAX){
    megapool_mgr.used[idx] = 0;
    megapool_mgr.ref_subpages[idx] = 0;
  }
  release(&megapool_mgr.lock);
}

// 释放拆解后的 4KB 子页
void
super_put_subpage(uint64 pa)
{
  acquire(&megapool_mgr.lock);
  int idx = (pa - (uint64)megapool) / MEGASIZE;
  if(idx >= 0 && idx < MEGA_MAX && megapool_mgr.used[idx]){
    megapool_mgr.ref_subpages[idx]--;
    
    // 当 512 个小页全部被 uvmunmap 释放掉后，自动回收整块超级页！
    if(megapool_mgr.ref_subpages[idx] <= 0){
      megapool_mgr.used[idx] = 0;
      megapool_mgr.ref_subpages[idx] = 0;
    }
  }
  release(&megapool_mgr.lock);
}

// 在 kernel/kalloc.c 中添加：
void
super_mark_decomposed(uint64 super_pa)
{
  acquire(&megapool_mgr.lock);
  int idx = (super_pa - (uint64)megapool) / MEGASIZE;
  if(idx >= 0 && idx < MEGA_MAX){
    megapool_mgr.ref_subpages[idx] = 512; // 标记该大页拆解为 512 个小页
  }
  release(&megapool_mgr.lock);
}