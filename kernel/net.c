#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "fs.h"
#include "sleeplock.h"
#include "file.h"
#include "net.h"

#define MAX_PORTS 32
#define MAX_QUEUE_LEN 16

struct udp_queue {
  int valid;
  uint16 port;
  struct spinlock lk;
  char *pkts[MAX_QUEUE_LEN];
  uint32 srcs[MAX_QUEUE_LEN];
  uint16 sports[MAX_QUEUE_LEN];
  int lens[MAX_QUEUE_LEN];
  int head;
  int tail;
  int count;
};

static struct udp_queue ports[MAX_PORTS];
static struct spinlock ports_lk;

// 可以在 net_init() 中初始化 ports_lk（如果 net.c 有 net_init 的话，没有的话可以在第一次使用时初始化）



// xv6's ethernet and IP addresses
static uint8 local_mac[ETHADDR_LEN] = { 0x52, 0x54, 0x00, 0x12, 0x34, 0x56 };
static uint32 local_ip = MAKE_IP_ADDR(10, 0, 2, 15);

// qemu host's ethernet address.
static uint8 host_mac[ETHADDR_LEN] = { 0x52, 0x55, 0x0a, 0x00, 0x02, 0x02 };

static struct spinlock netlock;

void
netinit(void)
{
  initlock(&netlock, "netlock");
}


uint64
sys_bind(void)
{
  int port;
  argint(0, &port); // 直接获取，不和 < 0 比较

  // 初始化全局锁（如果还没初始化）
  static int inited = 0;
  if (!inited) {
    initlock(&ports_lk, "ports_lk");
    for (int i = 0; i < MAX_PORTS; i++) {
      initlock(&ports[i].lk, "port_lk");
    }
    inited = 1;
  }

  acquire(&ports_lk);
  // 检查端口是否已经绑定，或者找一个空闲槽位
  for (int i = 0; i < MAX_PORTS; i++) {
    if (ports[i].valid && ports[i].port == (uint16)port) {
      release(&ports_lk);
      return 0; // 已经绑定过了直接返回成功
    }
  }

  for (int i = 0; i < MAX_PORTS; i++) {
    if (!ports[i].valid) {
      ports[i].valid = 1;
      ports[i].port = (uint16)port;
      ports[i].head = 0;
      ports[i].tail = 0;
      ports[i].count = 0;
      release(&ports_lk);
      return 0;
    }
  }
  release(&ports_lk);
  return -1; // 端口槽位满了
}

//
// unbind(int port)
// release any resources previously created by bind(port);
// from now on UDP packets addressed to port should be dropped.
//
uint64
sys_unbind(void)
{
  //
  // Optional: Your code here.
  //

  return 0;
}

//
// recv(int dport, int *src, short *sport, char *buf, int maxlen)
// if there's a received UDP packet already queued that was
// addressed to dport, then return it.
// otherwise wait for such a packet.
//
// sets *src to the IP source address.
// sets *sport to the UDP source port.
// copies up to maxlen bytes of UDP payload to buf.
// returns the number of bytes copied,
// and -1 if there was an error.
//
// dport, *src, and *sport are host byte order.
// bind(dport) must previously have been called.
//
uint64
sys_recv(void)
{
  int dport;
  uint64 src_ip_ptr;
  uint64 sport_ptr;
  uint64 buf_ptr;
  int maxlen;

  // 直接获取参数，不比较返回值
  argint(0, &dport);
  argaddr(1, &src_ip_ptr);
  argaddr(2, &sport_ptr);
  argaddr(3, &buf_ptr);
  argint(4, &maxlen);

  // 2. 查找对应的目标端口是否已经绑定
  acquire(&ports_lk);
  struct udp_queue *q = 0;
  for (int i = 0; i < MAX_PORTS; i++) {
    if (ports[i].valid && ports[i].port == (uint16)dport) {
      q = &ports[i];
      break;
    }
  }
  release(&ports_lk);

  if (!q) {
    return -1; // 该端口未绑定
  }

  // 3. 如果队列为空，则睡眠等待数据包到来
  acquire(&q->lk);
  while (q->count == 0) {
    sleep(q, &q->lk);
  }

  // 4. 从队列头部取出一个数据包
  char *pkt_buf = q->pkts[q->head];
  uint32 src_ip = q->srcs[q->head];
  uint16 sport = q->sports[q->head];
  int payload_len = q->lens[q->head];

  q->head = (q->head + 1) % MAX_QUEUE_LEN;
  q->count--;
  release(&q->lk);

  // 5. 解析指针位置，找到真正的 UDP Payload 数据
  struct eth *eth = (struct eth *)pkt_buf;
  struct ip *ip = (struct ip *)(eth + 1);
  struct udp *udp = (struct udp *)(ip + 1);
  char *payload = (char *)(udp + 1);

  int copy_len = payload_len < maxlen ? payload_len : maxlen;

  // 6. 将数据复制回用户空间
  struct proc *p = myproc();
  if (copyout(p->pagetable, src_ip_ptr, (char *)&src_ip, sizeof(src_ip)) < 0 ||
      copyout(p->pagetable, sport_ptr, (char *)&sport, sizeof(sport)) < 0 ||
      copyout(p->pagetable, buf_ptr, payload, copy_len) < 0) {
    kfree(pkt_buf);
    return -1;
  }

  // 7. 释放内存
  kfree(pkt_buf);
  
  return copy_len;
}

// This code is lifted from FreeBSD's ping.c, and is copyright by the Regents
// of the University of California.
static unsigned short
in_cksum(const unsigned char *addr, int len)
{
  int nleft = len;
  const unsigned short *w = (const unsigned short *)addr;
  unsigned int sum = 0;
  unsigned short answer = 0;

  /*
   * Our algorithm is simple, using a 32 bit accumulator (sum), we add
   * sequential 16 bit words to it, and at the end, fold back all the
   * carry bits from the top 16 bits into the lower 16 bits.
   */
  while (nleft > 1)  {
    sum += *w++;
    nleft -= 2;
  }

  /* mop up an odd byte, if necessary */
  if (nleft == 1) {
    *(unsigned char *)(&answer) = *(const unsigned char *)w;
    sum += answer;
  }

  /* add back carry outs from top 16 bits to low 16 bits */
  sum = (sum & 0xffff) + (sum >> 16);
  sum += (sum >> 16);
  /* guaranteed now that the lower 16 bits of sum are correct */

  answer = ~sum; /* truncate to 16 bits */
  return answer;
}

//
// send(int sport, int dst, int dport, char *buf, int len)
//
uint64
sys_send(void)
{
  struct proc *p = myproc();
  int sport;
  int dst;
  int dport;
  uint64 bufaddr;
  int len;

  argint(0, &sport);
  argint(1, &dst);
  argint(2, &dport);
  argaddr(3, &bufaddr);
  argint(4, &len);

  int total = len + sizeof(struct eth) + sizeof(struct ip) + sizeof(struct udp);
  if(total > PGSIZE)
    return -1;

  char *buf = kalloc();
  if(buf == 0){
    printf("sys_send: kalloc failed\n");
    return -1;
  }
  memset(buf, 0, PGSIZE);

  struct eth *eth = (struct eth *) buf;
  memmove(eth->dhost, host_mac, ETHADDR_LEN);
  memmove(eth->shost, local_mac, ETHADDR_LEN);
  eth->type = htons(ETHTYPE_IP);

  struct ip *ip = (struct ip *)(eth + 1);
  ip->ip_vhl = 0x45; // version 4, header length 4*5
  ip->ip_tos = 0;
  ip->ip_len = htons(sizeof(struct ip) + sizeof(struct udp) + len);
  ip->ip_id = 0;
  ip->ip_off = 0;
  ip->ip_ttl = 100;
  ip->ip_p = IPPROTO_UDP;
  ip->ip_src = htonl(local_ip);
  ip->ip_dst = htonl(dst);
  ip->ip_sum = in_cksum((unsigned char *)ip, sizeof(*ip));

  struct udp *udp = (struct udp *)(ip + 1);
  udp->sport = htons(sport);
  udp->dport = htons(dport);
  udp->ulen = htons(len + sizeof(struct udp));

  char *payload = (char *)(udp + 1);
  if(copyin(p->pagetable, payload, bufaddr, len) < 0){
    kfree(buf);
    printf("send: copyin failed\n");
    return -1;
  }

  e1000_transmit(buf, total);

  return 0;
}

void
ip_rx(char *buf, int len)
{
  // don't delete this printf; make grade depends on it.
  static int seen_ip = 0;
  if(seen_ip == 0)
    printf("ip_rx: received an IP packet\n");
  seen_ip = 1;

  // 1. 解析以太网头和 IP 头
  struct eth *eth = (struct eth *)buf;
  struct ip *ip = (struct ip *)(eth + 1);
  
  // 检查是否是 UDP 协议
  if (ip->ip_p != IPPROTO_UDP) {
    kfree(buf);
    return;
  }

  // 2. 解析 UDP 头
  struct udp *udp = (struct udp *)(ip + 1);

  uint16 dport = ntohs(udp->dport);
  uint16 sport = ntohs(udp->sport);
  uint32 src_ip = ntohl(ip->ip_src);
  int payload_len = ntohs(udp->ulen) - sizeof(struct udp);

  // 3. 查找是否有进程绑定了这个目标端口
  acquire(&ports_lk);
  struct udp_queue *q = 0;
  for (int i = 0; i < MAX_PORTS; i++) {
    if (ports[i].valid && ports[i].port == dport) {
      q = &ports[i];
      break;
    }
  }
  release(&ports_lk);

  if (!q) {
    // 端口未绑定，释放内存并丢弃
    kfree(buf);
    return;
  }

  // 4. 将包放入该端口的接收队列
  acquire(&q->lk);
  if (q->count >= MAX_QUEUE_LEN) {
    // 队列满了（达到16个），丢弃新包防滥用，必须释放内存！
    release(&q->lk);
    kfree(buf);
    return;
  }

  // 5. 存入队列
  q->pkts[q->tail] = buf;
  q->srcs[q->tail] = src_ip;
  q->sports[q->tail] = sport;
  q->lens[q->tail] = payload_len;
  
  q->tail = (q->tail + 1) % MAX_QUEUE_LEN;
  q->count++;

  // 6. 唤醒在 sys_recv 中等待的进程
  wakeup(q);
  release(&q->lk);
}

//
// send an ARP reply packet to tell qemu to map
// xv6's ip address to its ethernet address.
// this is the bare minimum needed to persuade
// qemu to send IP packets to xv6; the real ARP
// protocol is more complex.
//
void
arp_rx(char *inbuf)
{
  static int seen_arp = 0;

  if(seen_arp){
    kfree(inbuf);
    return;
  }
  printf("arp_rx: received an ARP packet\n");
  seen_arp = 1;

  struct eth *ineth = (struct eth *) inbuf;
  struct arp *inarp = (struct arp *) (ineth + 1);

  char *buf = kalloc();
  if(buf == 0)
    panic("send_arp_reply");
  
  struct eth *eth = (struct eth *) buf;
  memmove(eth->dhost, ineth->shost, ETHADDR_LEN); // ethernet destination = query source
  memmove(eth->shost, local_mac, ETHADDR_LEN); // ethernet source = xv6's ethernet address
  eth->type = htons(ETHTYPE_ARP);

  struct arp *arp = (struct arp *)(eth + 1);
  arp->hrd = htons(ARP_HRD_ETHER);
  arp->pro = htons(ETHTYPE_IP);
  arp->hln = ETHADDR_LEN;
  arp->pln = sizeof(uint32);
  arp->op = htons(ARP_OP_REPLY);

  memmove(arp->sha, local_mac, ETHADDR_LEN);
  arp->sip = htonl(local_ip);
  memmove(arp->tha, ineth->shost, ETHADDR_LEN);
  arp->tip = inarp->sip;

  e1000_transmit(buf, sizeof(*eth) + sizeof(*arp));

  kfree(inbuf);
}

void
net_rx(char *buf, int len)
{
  struct eth *eth = (struct eth *) buf;

  if(len >= sizeof(struct eth) + sizeof(struct arp) &&
     ntohs(eth->type) == ETHTYPE_ARP){
    arp_rx(buf);
  } else if(len >= sizeof(struct eth) + sizeof(struct ip) &&
     ntohs(eth->type) == ETHTYPE_IP){
    ip_rx(buf, len);
  } else {
    kfree(buf);
  }
}
