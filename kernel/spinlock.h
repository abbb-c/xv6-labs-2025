// Mutual exclusion lock.
struct spinlock {
  uint locked;       // Is the lock held?

  // For debugging:
  char *name;        // Name of lock.
  struct cpu *cpu;   // The cpu holding the lock.
#ifdef LAB_LOCK
  int nts;
  int n;
#endif
};

#ifdef LAB_LOCK
// Reader-writer lock.
struct rwspinlock {
  struct spinlock l;    // 框架里原本就有的底层自旋锁
  int readers;          // 当前读者数量
  int write_waiters;    // 等待中的写者数量（实现写优先）
  int writing;          // 是否有写者正在写 (0 或 1)
};
#endif
