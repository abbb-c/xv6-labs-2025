// Physical memory allocator, for user processes,
// kernel stacks, page table pages,
// and pipe buffers. Allocates whole 4096‑byte pages.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"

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

// 物理页引用计数
struct spinlock ref_lock;
int refcnt[(PHYSTOP - KERNBASE) / PGSIZE];

inline int
pa2idx(uint64 pa)
{
  return (pa - KERNBASE) / PGSIZE;
}

void
kinit()
{
  initlock(&kmem.lock, "kmem");
  initlock(&ref_lock, "ref_lock");
  freerange(end, (void*)PHYSTOP);
}

void
freerange(void *pa_start, void *pa_end)
{
  char *p;
  p = (char*)PGROUNDUP((uint64)pa_start);
  for(; p + PGSIZE <= (char*)pa_end; p += PGSIZE) {
    refcnt[pa2idx((uint64)p)] = 1; // 后续kfree会把该计数减到0
    kfree(p);
  }
}

// 释放v指向的物理内存页
// 正常情况下该页应当由kalloc返回。
// 例外：内存分配器初始化阶段，见上方kinit。
void
kfree(void *pa)
{
  struct run *r;

  if(((uint64)pa % PGSIZE) != 0 || (char*)pa < end || (uint64)pa >= PHYSTOP)
    panic("kfree");

  acquire(&ref_lock);
  int idx = pa2idx((uint64)pa);
  if(refcnt[idx] > 0) {
    refcnt[idx]--;
  }
  if(refcnt[idx] > 0) {
    release(&ref_lock);
    return;
  }
  release(&ref_lock);

  // 填充垃圾数据，用于捕获悬空引用
  memset(pa, 1, PGSIZE);

  r = (struct run*)pa;

  acquire(&kmem.lock);
  r->next = kmem.freelist;
  kmem.freelist = r;
  release(&kmem.lock);
}

// 分配一个4096字节物理页。
// 返回内核可用的指针；内存分配失败返回0。
void*
kalloc(void)
{
  struct run *r;

  acquire(&kmem.lock);
  r = kmem.freelist;
  if(r)
    kmem.freelist = r->next;
  release(&kmem.lock);

  if(r){
    memset((void*)r, 5, PGSIZE); // 填充垃圾数据
    acquire(&ref_lock);
    int idx = pa2idx((uint64)r);
    refcnt[idx] = 1; // 新页初始引用计数置1
    release(&ref_lock);
  }

  return (void*)r;
}

// 引用计数辅助函数
void
incref(uint64 pa)
{
  acquire(&ref_lock);
  refcnt[pa2idx(pa)]++;
  release(&ref_lock);
}

int
getref(uint64 pa)
{
  acquire(&ref_lock);
  int c = refcnt[pa2idx(pa)];
  release(&ref_lock);
  return c;
}