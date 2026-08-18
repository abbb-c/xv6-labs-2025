#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "e1000_dev.h"

#define TX_RING_SIZE 16
static struct tx_desc tx_ring[TX_RING_SIZE] __attribute__((aligned(16)));

#define RX_RING_SIZE 16
static struct rx_desc rx_ring[RX_RING_SIZE] __attribute__((aligned(16)));

// remember where the e1000's registers live.
static volatile uint32 *regs;

struct spinlock e1000_lock;

//
static char *tx_bufs[TX_RING_SIZE];


// called by pci_init().
// xregs is the memory address at which the
// e1000's registers are mapped.
// this code loosely follows the initialization directions
// in Chapter 14 of Intel's Software Developer's Manual.
void
e1000_init(uint32 *xregs)
{
  int i;

  initlock(&e1000_lock, "e1000");

  regs = xregs;

  // Reset the device
  regs[E1000_IMS] = 0; // disable interrupts
  regs[E1000_CTL] |= E1000_CTL_RST;
  regs[E1000_IMS] = 0; // redisable interrupts
  __sync_synchronize();

  // [E1000 14.5] Transmit initialization
  memset(tx_ring, 0, sizeof(tx_ring));
  for (i = 0; i < TX_RING_SIZE; i++) {
    tx_ring[i].status = E1000_TXD_STAT_DD;
    tx_ring[i].addr = 0;
  }
  regs[E1000_TDBAL] = (uint64) tx_ring;
  if(sizeof(tx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_TDLEN] = sizeof(tx_ring);
  regs[E1000_TDH] = regs[E1000_TDT] = 0;
  
  // [E1000 14.4] Receive initialization
  memset(rx_ring, 0, sizeof(rx_ring));
  for (i = 0; i < RX_RING_SIZE; i++) {
    rx_ring[i].addr = (uint64) kalloc();
    if (!rx_ring[i].addr)
      panic("e1000");
  }
  regs[E1000_RDBAL] = (uint64) rx_ring;
  if(sizeof(rx_ring) % 128 != 0)
    panic("e1000");
  regs[E1000_RDH] = 0;
  regs[E1000_RDT] = RX_RING_SIZE - 1;
  regs[E1000_RDLEN] = sizeof(rx_ring);

  // filter by qemu's MAC address, 52:54:00:12:34:56
  regs[E1000_RA] = 0x12005452;
  regs[E1000_RA+1] = 0x5634 | (1<<31);
  // multicast table
  for (int i = 0; i < 4096/32; i++)
    regs[E1000_MTA + i] = 0;

  // transmitter control bits.
  regs[E1000_TCTL] = E1000_TCTL_EN |  // enable
    E1000_TCTL_PSP |                  // pad short packets
    (0x10 << E1000_TCTL_CT_SHIFT) |   // collision stuff
    (0x40 << E1000_TCTL_COLD_SHIFT);
  regs[E1000_TIPG] = 10 | (8<<10) | (6<<20); // inter-pkt gap

  // receiver control bits.
  regs[E1000_RCTL] = E1000_RCTL_EN | // enable receiver
    E1000_RCTL_BAM |                 // enable broadcast
    E1000_RCTL_SZ_2048 |             // 2048-byte rx buffers
    E1000_RCTL_SECRC;                // strip CRC
  
  // ask e1000 for receive interrupts.
  regs[E1000_RDTR] = 0; // interrupt after every received packet (no timer)
  regs[E1000_RADV] = 0; // interrupt after every packet (no timer)
  regs[E1000_IMS] = (1 << 7); // RXDW -- Receiver Descriptor Write Back
}

int
e1000_transmit(char *buf, int len)
{
  // 1. 获取锁
  acquire(&e1000_lock);

  // 2. 获取当前尾部索引 TDT
  uint32 tail = regs[E1000_TDT];

  // 3. 检查环形队列是否满了 (DD 位未设置且长度不为 0)
  if (!(tx_ring[tail].status & E1000_TXD_STAT_DD) && tx_ring[tail].length != 0) {
    release(&e1000_lock);
    return -1;
  }

  // 4. 关键修复：如果这个描述符槽位之前关联过旧的发送 buf，现在它已经发送完毕了，必须释放它以防内存泄漏！
  if (tx_bufs[tail] != 0) {
    kfree(tx_bufs[tail]);
    tx_bufs[tail] = 0;
  }

  // 5. 记录当前的 buf，以便下次复用槽位时释放
  tx_bufs[tail] = buf;

  // 6. 填充当前发送描述符
  tx_ring[tail].addr = (uint64)buf;
  tx_ring[tail].length = (uint16)len;
  tx_ring[tail].cmd = E1000_TXD_CMD_EOP | E1000_TXD_CMD_RS;
  tx_ring[tail].status = 0;

  // 7. 更新 TDT 寄存器，通知网卡发送
  regs[E1000_TDT] = (tail + 1) % TX_RING_SIZE;

  release(&e1000_lock);
  return 0;
}

static void
e1000_recv(void)
{
  // 1. 获取当前 RDT 寄存器，计算下一个要检查的描述符索引
  uint32 tail = regs[E1000_RDT];
  uint32 idx = (tail + 1) % RX_RING_SIZE;

  // 2. 循环检查是否有新包到达 (DD 位)
  while (rx_ring[idx].status & E1000_RXD_STAT_DD) {
    // 获取接收到的数据包地址和长度
    // 在 e1000_init 中，rx_ring[idx].addr 指向通过 kalloc 分配的内存页
    char *buf = (char *)rx_ring[idx].addr;
    uint16 len = rx_ring[idx].length;

    // 将收到的数据包递交给上层网络栈 net_rx
    net_rx(buf, len);

    // 为网卡重新分配一个新的内存页，以替换刚刚被拿走的 buffer
    char *new_buf = (char *)kalloc();
    if (new_buf == 0)
      panic("e1000_recv: kalloc failed");

    rx_ring[idx].addr = (uint64)new_buf;
    rx_ring[idx].length = 0;
    rx_ring[idx].status = 0;

    // 更新 RDT 寄存器
    regs[E1000_RDT] = idx;

    tail = idx;
    idx = (tail + 1) % RX_RING_SIZE;
  }
}

void
e1000_intr(void)
{
  // tell the e1000 we've seen this interrupt;
  // without this the e1000 won't raise any
  // further interrupts.
  regs[E1000_ICR] = 0xffffffff;

  e1000_recv();
}
