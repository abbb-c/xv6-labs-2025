#include "param.h"
#include "types.h"
#include "memlayout.h"
#include "elf.h"
#include "riscv.h"
#include "defs.h"
#include "spinlock.h"
#include "proc.h"
#include "fs.h"

/*
 * the kernel's page table.
 */
pagetable_t kernel_pagetable;

extern char etext[];  // kernel.ld sets this to end of kernel code.

extern char trampoline[]; // trampoline.S

int             map_superpage(pagetable_t, uint64, uint64, int);

// Make a direct-map page table for the kernel.
pagetable_t
kvmmake(void)
{
  pagetable_t kpgtbl;

  kpgtbl = (pagetable_t) kalloc();
  memset(kpgtbl, 0, PGSIZE);

  // uart registers
  kvmmap(kpgtbl, UART0, UART0, PGSIZE, PTE_R | PTE_W);

  // virtio mmio disk interface
  kvmmap(kpgtbl, VIRTIO0, VIRTIO0, PGSIZE, PTE_R | PTE_W);

#ifdef LAB_NET
  // PCI-E ECAM (configuration space), for pci.c
  kvmmap(kpgtbl, 0x30000000L, 0x30000000L, 0x10000000, PTE_R | PTE_W);

  // pci.c maps the e1000's registers here.
  kvmmap(kpgtbl, 0x40000000L, 0x40000000L, 0x20000, PTE_R | PTE_W);
#endif  

  // PLIC
  kvmmap(kpgtbl, PLIC, PLIC, 0x4000000, PTE_R | PTE_W);

  // map kernel text executable and read-only.
  kvmmap(kpgtbl, KERNBASE, KERNBASE, (uint64)etext-KERNBASE, PTE_R | PTE_X);

  // map kernel data and the physical RAM we'll make use of.
  kvmmap(kpgtbl, (uint64)etext, (uint64)etext, PHYSTOP-(uint64)etext, PTE_R | PTE_W);

  // map the trampoline for trap entry/exit to
  // the highest virtual address in the kernel.
  kvmmap(kpgtbl, TRAMPOLINE, (uint64)trampoline, PGSIZE, PTE_R | PTE_X);

  // allocate and map a kernel stack for each process.
  proc_mapstacks(kpgtbl);
  
  return kpgtbl;
}

// Initialize the kernel_pagetable, shared by all CPUs.
void
kvminit(void)
{
  kernel_pagetable = kvmmake();
}

// Switch the current CPU's h/w page table register to
// the kernel's page table, and enable paging.
void
kvminithart()
{
  // wait for any previous writes to the page table memory to finish.
  sfence_vma();

  w_satp(MAKE_SATP(kernel_pagetable));

  // flush stale entries from the TLB.
  sfence_vma();
}

// Return the address of the PTE in page table pagetable
// that corresponds to virtual address va.  If alloc!=0,
// create any required page-table pages.
//
// The risc-v Sv39 scheme has three levels of page-table
// pages. A page-table page contains 512 64-bit PTEs.
// A 64-bit virtual address is split into five fields:
//   39..63 -- must be zero.
//   30..38 -- 9 bits of level-2 index.
//   21..29 -- 9 bits of level-1 index.
//   12..20 -- 9 bits of level-0 index.
//    0..11 -- 12 bits of byte offset within the page.
pte_t *
walk(pagetable_t pagetable, uint64 va, int alloc)
{
  if(va >= MAXVA)
    panic("walk");

  for(int level = 2; level > 0; level--){
    pte_t *pte = &pagetable[PX(level, va)];

    if(*pte & PTE_V){
      // 🚨 必须无条件判断！如果当前层级是个 Leaf PTE（超级页，包含 R/W/X 权限），直接返回该 PTE 指针
      if((*pte & (PTE_R | PTE_W | PTE_X)) != 0)
        return pte;

      pagetable = (pagetable_t)PTE2PA(*pte);

    } else {

      if(!alloc || (pagetable = (pagetable_t)kalloc()) == 0)
        return 0;

      memset(pagetable, 0, PGSIZE);

      *pte = PA2PTE(pagetable) | PTE_V;
    }
  }

  return &pagetable[PX(0, va)];
}


// walk to level 1 page table entry, no allocation if alloc=0
pte_t *
walk_l1(pagetable_t pagetable, uint64 va, int alloc)
{
  // 1. 取 Level 2 页表项（最高级页表）
  pte_t *pte = &pagetable[PX(2, va)];

  if(*pte & PTE_V) {
    // 如果 Level 2 项有效，拿到 Level 1 页表的物理地址
    pagetable = (pagetable_t)PTE2PA(*pte);
  } else {
    // 如果 Level 2 项无效，且 alloc 为 1，则分配一个新的 Level 1 页表页
    if(!alloc || (pagetable = (pde_t*)kalloc()) == 0)
      return 0;
    memset(pagetable, 0, PGSIZE);
    *pte = PA2PTE(pagetable) | PTE_V;
  }

  // 2. 直接返回指向 Level 1 PTE 的指针！到这里就结束了！
  // 绝对不能继续走 PX(0, va) 找 Level 0！
  return &pagetable[PX(1, va)];
}

int
is_superpage(pte_t *pte)
{
  if(pte == 0 || (*pte & PTE_V) == 0)
    return 0;
// 必须同时具备 Valid 和 (R | W | X) 权限位
  if((*pte & PTE_V) && (*pte & (PTE_R | PTE_W | PTE_X)))
    return 1;
  return 0;
}


uint64
walkaddr(pagetable_t pagetable, uint64 va)
{
  if(va >= MAXVA)
    return 0;

  // ---------- L2 ----------
  pte_t *l2 = &pagetable[PX(2, va)];
  if((*l2 & PTE_V) == 0)
    return 0;

  pagetable_t l1tab = (pagetable_t)PTE2PA(*l2);

  // ---------- L1 ----------
  pte_t *l1 = &l1tab[PX(1, va)];
  if((*l1 & PTE_V) == 0)
    return 0;

  // ---------- superpage ----------
  if(PTE_LEAF(*l1)){
    if((*l1 & PTE_U) == 0)
      return 0;

    return PTE2PA(*l1) + (va & MEGAOFFSET);
  }

  // ---------- L0 ----------
  pagetable_t l0tab = (pagetable_t)PTE2PA(*l1);

  pte_t *l0 = &l0tab[PX(0, va)];

  if((*l0 & PTE_V) == 0)
    return 0;

  if((*l0 & PTE_U) == 0)
    return 0;

  return PTE2PA(*l0) + (va & (PGSIZE - 1));
}

static void
_vmprint(pagetable_t pt, int level, uint64 baseva)
{
  for (int i = 0; i < 512; i++) {
    pte_t pte = pt[i];
    if (!(pte & PTE_V))
      continue;

    // 计算当前条目对应的虚拟地址 (va)
    uint64 va = baseva | ((uint64)i << (12 + 9 * level));

    // 1. 严格按照要求打印缩进 " .."
    for (int l = 2; l >= level; l--) {
      printf(" ..");
    }

    uint64 pa = PTE2PA(pte);

    // 2. 无论是否叶子节点，都统一打印 va, pte, pa
    printf("%p: pte %p pa %p\n", (void*)va, (void*)pte, (void*)pa);

    // 3. 若非叶子节点，继续向下递归
    if ((pte & (PTE_R | PTE_W | PTE_X)) == 0) {
      _vmprint((pagetable_t)pa, level - 1, va);
    }
  }
}

#if defined(LAB_PGTBL) || defined(SOL_MMAP) || defined(SOL_COW)

void
vmprint(pagetable_t pagetable) {
  printf("page table %p\n", (void*)pagetable);
  _vmprint(pagetable, 2, 0);
}

#endif



// add a mapping to the kernel page table.
// only used when booting.
// does not flush TLB or enable paging.
void
kvmmap(pagetable_t kpgtbl, uint64 va, uint64 pa, uint64 sz, int perm)
{
  if(mappages(kpgtbl, va, sz, pa, perm) != 0)
    panic("kvmmap");
}

// Create PTEs for virtual addresses starting at va that refer to
// physical addresses starting at pa.
// va and size MUST be page-aligned.
// Returns 0 on success, -1 if walk() couldn't
// allocate a needed page-table page.
int
mappages(pagetable_t pagetable, uint64 va, uint64 size, uint64 pa, int perm)
{
  uint64 a, last;
  pte_t *pte;

  if((va % PGSIZE) != 0)
    panic("mappages: va not aligned");

  if((size % PGSIZE) != 0)
    panic("mappages: size not aligned");

  if(size == 0)
    panic("mappages: size");
  
  a = va;
  last = va + size - PGSIZE;
  for(;;){
    if((pte = walk(pagetable, a, 1)) == 0)
      return -1;
    if(*pte & PTE_V)
      panic("mappages: remap");
    *pte = PA2PTE(pa) | perm | PTE_V;
    if(a == last)
      break;
    a += PGSIZE;
    pa += PGSIZE;
  }
  return 0;
}

// create an empty user page table.
// returns 0 if out of memory.
pagetable_t
uvmcreate()
{
  pagetable_t pagetable;
  pagetable = (pagetable_t) kalloc();
  if(pagetable == 0)
    return 0;
  memset(pagetable, 0, PGSIZE);
  return pagetable;
}


pte_t*
super_decompose(pte_t *l1_pte, uint64 va)
{
  char *mem = kalloc();
  if(mem == 0)
    return 0; // 内存不足
  
  memset(mem, 0, PGSIZE);
  pagetable_t l0_pgtbl = (pagetable_t)mem;

  uint64 super_pa = PTE2PA(*l1_pte);

  // -------------------------------------------------------------
  // 替换掉之前在 vm.c 里的 acquire(&megapool_mgr.lock) 那段代码！
  // 直接调用我们在 kalloc.c 中封装的函数：
  super_mark_decomposed(super_pa);
  // -------------------------------------------------------------

  // 提取权限并填充 L0 页表
  uint64 pte_rights = *l1_pte & (PTE_R | PTE_W | PTE_X | PTE_U | PTE_V);
  for(int i = 0; i < 512; i++){
    uint64 sub_pa = super_pa + ((uint64)i * PGSIZE);
    l0_pgtbl[i] = PA2PTE(sub_pa) | pte_rights;
  }

  // 将 L1 设置为目录项 (Non-leaf PTE)
  *l1_pte = PA2PTE((uint64)l0_pgtbl) | PTE_V;

  sfence_vma(); // 刷新 TLB

  int l0_idx = (va >> 12) & 0x1FF; 
  return &l0_pgtbl[l0_idx];
}

// kernel/vm.c

void
uvmunmap(pagetable_t pagetable, uint64 va, uint64 npages, int do_free)
{
  uint64 a;
  pte_t *pte;

  if((va % PGSIZE) != 0)
    panic("uvmunmap: not aligned");

  for(a = va; a < va + npages * PGSIZE; ){
    // 1. 检查 Level 1 是否是 2MB 超级页
    pte = walk_l1(pagetable, a, 0);
    if(pte && (*pte & PTE_V) && ((*pte & (PTE_R | PTE_W | PTE_X)) != 0)){
      // ✅ 情况 A：完美对齐且覆盖完整 2MB，直接解映射整块大页
      if((a % MEGASIZE == 0) && (a + MEGASIZE <= va + npages * PGSIZE)){
        uint64 pa = PTE2PA(*pte);
        *pte = 0; // 清空 L1 大页表项

        if(do_free){
          superfree((void*)pa); // 完整归还大页
        }

        a += MEGASIZE;
        continue;
      }

      // 🚨 情况 B：非完整解映射，强制拆解为 512 个 4KB 页表项
      if(super_decompose(pte, a) == 0){
        panic("uvmunmap: super_decompose failed");
      }
      // 拆解完成后，程序流程自然掉落到下方按 4KB 处理！
    }

    // 2. 处理普通 4KB 页（或拆解出来的 4KB 页）
    pte = walk(pagetable, a, 0);
    if(pte == 0 || (*pte & PTE_V) == 0){
      a += PGSIZE;
      continue;
    }

    if((*pte & (PTE_R | PTE_W | PTE_X)) == 0){
      a += PGSIZE;
      continue;
    }

    uint64 pa = PTE2PA(*pte);
    *pte = 0; // 清空 L0 页表项

    if(do_free){
      if(is_megapool_pa(pa)){
        // 🚨 拆解出的 4KB 页：递减计数，全解映射时自动 superfree
        super_put_subpage(pa);
      } else {
        // 普通动态物理页
        kfree((void*)pa);
      }
    }

    a += PGSIZE;
  }
}

uint64
uvmalloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz, int xperm)
{
  char *mem;
  uint64 a;

  if(newsz < oldsz)
    return oldsz;

  oldsz = PGROUNDUP(oldsz);
  for(a = oldsz; a < newsz; ){
    // 检查是否符合超级页分配条件 (2MB 对齐且剩余大小 >= 2MB)
    if((a % MEGASIZE == 0) && (newsz - a >= MEGASIZE)) {
      mem = superalloc();
      if(mem != 0){
        if(map_superpage(pagetable, a, (uint64)mem, PTE_R | PTE_W | PTE_U | xperm) < 0){
          superfree(mem);
          uvmdealloc(pagetable, a, oldsz);
          return 0;
        }
        a += MEGASIZE; // 步长推进 2MB
        continue;
      }
      // 🚨 若 superalloc() 返回 0 (超级页池耗尽)，不报错，直接降级走下方 4KB 逻辑
    }

    // 普通 4KB 页分配逻辑
    mem = kalloc();
    if(mem == 0){
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
    memset(mem, 0, PGSIZE);
    if(mappages(pagetable, a, PGSIZE, (uint64)mem, PTE_R | PTE_W | PTE_U | xperm) < 0){
      kfree(mem);
      uvmdealloc(pagetable, a, oldsz);
      return 0;
    }
    a += PGSIZE;
  }
  return newsz;
}

uint64
uvmdealloc(pagetable_t pagetable, uint64 oldsz, uint64 newsz)
{
  if(newsz >= oldsz)
    return oldsz;

  uint64 split_mega = newsz & ~MEGAOFFSET;
  if(split_mega != 0 && split_mega < oldsz){
    pte_t *l1 = walk_l1(pagetable, split_mega, 0);
    if(l1 && (*l1 & PTE_V) && (*l1 & (PTE_R|PTE_W|PTE_X))){
      uint64 big_pa = PTE2PA(*l1);
      int perm = PTE_FLAGS(*l1);
      // 清空超页PTE
      *l1 = 0;
      // 逐4K重建映射
      for(int i = 0; i < 512; i++){
        uint64 sub_va = split_mega + i * PGSIZE;
        uint64 sub_pa = big_pa + i * PGSIZE;
        if(mappages(pagetable, sub_va, PGSIZE, sub_pa, perm) < 0){
          panic("uvmdealloc demote mappages fail");
        }
      }
    }
  }

  uint64 end = PGROUNDUP(newsz);
  uint64 old_end = PGROUNDUP(oldsz);
  if(end < old_end){
    uint64 n = (old_end - end) / PGSIZE;
    uvmunmap(pagetable, end, n, 1);
  }
  return newsz;
}



void
freewalk(pagetable_t pagetable)
{
  for(int i = 0; i < 512; i++){
    pte_t pte = pagetable[i];
    
    if(pte & PTE_V){
      // 如果仍然存在 Leaf PTE (R/W/X != 0)，说明 uvmunmap 漏扫了，必须 panic 报警！
      if(pte & (PTE_R | PTE_W | PTE_X)){
        panic("freewalk: leaf");
      } 
      // 递归释放下一层页表 (Directory Entry)
      else {
        uint64 child = PTE2PA(pte);
        freewalk((pagetable_t)child);
        pagetable[i] = 0;
      }
    }
  }
  // 释放当前页表页本身
  kfree((void*)pagetable);
}


// Free user memory pages,
// then free page-table pages.
void
uvmfree(pagetable_t pagetable, uint64 sz)
{
  if(sz > 0)
    uvmunmap(pagetable, 0, PGROUNDUP(sz)/PGSIZE, 1);
  freewalk(pagetable);
}

// 为 new 页表建立 2MB 超级页映射
int
map_superpage(pagetable_t pagetable, uint64 va, uint64 pa, int perm)
{
  if(va % MEGASIZE != 0 || pa % MEGASIZE != 0)
    return -1;

  pte_t *pte = walk_l1(pagetable, va, 1); 
  if(pte == 0)
    return -1;
  
  // 严格检查：只要已经存在 Valid 映射，都不允许覆盖！
  if(*pte & PTE_V)
    return -1; 

  // 🚨 修正：严格过滤 perm，只保留 R/W/X/U，防止脏位干扰
  uint64 valid_perm = perm & (PTE_R | PTE_W | PTE_X | PTE_U);

  *pte = PA2PTE(pa) | valid_perm | PTE_V;
  return 0;
}


int
uvmcopy(pagetable_t old, pagetable_t new, uint64 sz)
{
  uint64 va;
  pte_t *l1_pte, *pte;
  uint64 pa;
  uint32 flags;
  char *mem;

  for(va = 0; va < sz; ){
    l1_pte = walk_l1(old, va, 0);

    // 检查父进程在 L1 是否是大页
    if(l1_pte && (*l1_pte & PTE_V) && (*l1_pte & (PTE_R | PTE_W | PTE_X))){
      pa = PTE2PA(*l1_pte);
      flags = PTE_FLAGS(*l1_pte);

      // 情况 A: 对齐且空间够 2MB，尝试给子进程申请大页
      if((va % MEGASIZE == 0) && (va + MEGASIZE <= sz)){
        if((mem = superalloc()) != 0){
          memmove(mem, (void*)pa, MEGASIZE);
          if(map_superpage(new, va, (uint64)mem, flags) == 0){
            va += MEGASIZE; // 成功！步进 2MB
            continue;
          }
          superfree(mem); // 映射失败，释放申请的大页
        }
      }

      // 情况 B: 大页池空了，或者不对齐！
      // 🚨 注意：绝对不要 decompose(l1_pte) 父进程！
      // 而是逐个 4KB 复制父进程大页里的内容到子进程的 4KB 小页中！
      if((mem = kalloc()) == 0)
        goto err;
      
      // 计算当前 va 在父进程 2MB 大页中的实际物理偏移
      uint64 sub_pa = pa + (va % MEGASIZE); 
      memmove(mem, (void*)sub_pa, PGSIZE);

      if(mappages(new, va, PGSIZE, (uint64)mem, flags) < 0){
        kfree(mem);
        goto err;
      }

      va += PGSIZE; // 降级为 4KB 步进
      continue;
    }

    // 普通 4KB 页逻辑...
    pte = walk(old, va, 0);
    if(pte == 0 || (*pte & PTE_V) == 0){
      va += PGSIZE;
      continue;
    }

    pa = PTE2PA(*pte);
    flags = PTE_FLAGS(*pte);

    if((mem = kalloc()) == 0)
      goto err;

    memmove(mem, (void*)pa, PGSIZE);

    if(mappages(new, va, PGSIZE, (uint64)mem, flags) < 0){
      kfree(mem);
      goto err;
    }

    va += PGSIZE;
  }

  return 0;

err:
  uvmunmap(new, 0, va / PGSIZE, 1);
  return -1;
}

// mark a PTE invalid for user access.
// used by exec for the user stack guard page.
void
uvmclear(pagetable_t pagetable, uint64 va)
{
  pte_t *pte;
  
  pte = walk(pagetable, va, 0);
  if(pte == 0)
    panic("uvmclear");
  *pte &= ~PTE_U;
}

// Copy from kernel to user.
// Copy len bytes from src to virtual address dstva in a given page table.
// Return 0 on success, -1 on error.
int
copyout(pagetable_t pagetable, uint64 dstva, char *src, uint64 len)
{
  uint64 n, va0, pa0;
  pte_t *pte;

  while(len > 0){
    va0 = PGROUNDDOWN(dstva);
    if (va0 >= MAXVA)
      return -1;

    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0) {
      if((pa0 = vmfault(pagetable, va0, 0)) == 0) {
        return -1;
      }
    }

    if((pte = walk(pagetable, va0, 0)) == 0) {
      // printf("copyout: pte should exist %lx %ld\n", dstva, len);
      return -1;
    }


    // forbid copyout over read-only user text pages.
    if((*pte & PTE_W) == 0)
      return -1;
    
    n = PGSIZE - (dstva - va0);
    if(n > len)
      n = len;
    memmove((void *)(pa0 + (dstva - va0)), src, n);

    len -= n;
    src += n;
    dstva = va0 + PGSIZE;
  }
  return 0;
}

// Copy from user to kernel.
// Copy len bytes to dst from virtual address srcva in a given page table.
// Return 0 on success, -1 on error.
int
copyin(pagetable_t pagetable, char *dst, uint64 srcva, uint64 len)
{
  uint64 n, va0, pa0;
  
  while(len > 0){
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0) {
      if((pa0 = vmfault(pagetable, va0, 0)) == 0) {
        return -1;
      }
    }
    n = PGSIZE - (srcva - va0);
    if(n > len)
      n = len;
    memmove(dst, (void *)(pa0 + (srcva - va0)), n);

    len -= n;
    dst += n;
    srcva = va0 + PGSIZE;
  }
  return 0;
}

// Copy a null-terminated string from user to kernel.
// Copy bytes to dst from virtual address srcva in a given page table,
// until a '\0', or max.
// Return 0 on success, -1 on error.
int
copyinstr(pagetable_t pagetable, char *dst, uint64 srcva, uint64 max)
{
  uint64 n, va0, pa0;
  int got_null = 0;

  while(got_null == 0 && max > 0){
    va0 = PGROUNDDOWN(srcva);
    pa0 = walkaddr(pagetable, va0);
    if(pa0 == 0)
      return -1;
    n = PGSIZE - (srcva - va0);
    if(n > max)
      n = max;

    char *p = (char *) (pa0 + (srcva - va0));
    while(n > 0){
      if(*p == '\0'){
        *dst = '\0';
        got_null = 1;
        break;
      } else {
        *dst = *p;
      }
      --n;
      --max;
      p++;
      dst++;
    }

    srcva = va0 + PGSIZE;
  }
  if(got_null){
    return 0;
  } else {
    return -1;
  }
}




// allocate and map user memory if process is referencing a page
// that was lazily allocated in sys_sbrk().
// returns 0 if va is invalid or already mapped, or if
// out of physical memory, and physical address if successful.
int
vmfault(pagetable_t pagetable, uint64 va, int is_write)
{
  uint64 mem;
  struct proc *p = myproc();

  if (va >= p->sz)
    return -1;

  va = PGROUNDDOWN(va);

  // 🚨 检查 1：优先检查 Level 1 是否已经是 2MB 超级页
  pte_t *l1_pte = walk_l1(pagetable, va, 0);
  if (l1_pte && (*l1_pte & PTE_V) && ((*l1_pte & (PTE_R | PTE_W | PTE_X)) != 0)) {
    // 该地址属于一个 2MB 超级页！
    if (is_write && !(*l1_pte & PTE_W)) {
      *l1_pte |= PTE_W;
      sfence_vma();
      return 0;
    }
    return -1; // 已经是 Valid 大页且不需要/无法补写权限
  }

  // 🚨 检查 2：检查标准的 Level 0 4KB 页
  pte_t *pte = walk(pagetable, va, 0);
  if (pte != 0 && (*pte & PTE_V)) {
    if (is_write && !(*pte & PTE_W)) {
      *pte |= PTE_W;
      sfence_vma();
      return 0;
    }
    return -1;
  }

  // 3. 真正的未映射页面：分配 4KB 并映射
  mem = (uint64)kalloc();
  if (mem == 0)
    return -1;

  memset((void *)mem, 0, PGSIZE);

  if (mappages(pagetable, va, PGSIZE, mem, PTE_W | PTE_U | PTE_R | PTE_V) != 0) {
    kfree((void *)mem);
    return -1;
  }

  sfence_vma();
  return 0;
}

int
ismapped(pagetable_t pagetable, uint64 va) {
  pte_t *pte = walk(pagetable, va, 0);
  if (pte == 0) {
    return 0;
  }
  if (*pte & PTE_V){
    return 1;
  }
  return 0;
}



#ifdef LAB_PGTBL
pte_t*
pgpte(pagetable_t pagetable, uint64 va) {
  return walk(pagetable, va, 0);
}
#endif
