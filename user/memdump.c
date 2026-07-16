#include "kernel/types.h"
#include "user/user.h"
#include "kernel/fcntl.h"

void memdump(char *fmt, char *data);

int
main(int argc, char *argv[])
{
  if(argc == 1){
    printf("Example 1:\n");
    int a[2] = { 61810, 2025 };
    memdump("ii", (char*) a);
    
    printf("Example 2:\n");
    memdump("S", "a string");
    
    printf("Example 3:\n");
    char *s = "another";
    memdump("s", (char *) &s);

    struct sss {
      char *ptr;
      int num1;
      short num2;
      char byte;
      char bytes[8];
    } example;
    
    example.ptr = "hello";
    example.num1 = 1819438967;
    example.num2 = 100;
    example.byte = 'z';
    strcpy(example.bytes, "xyzzy");
    
    printf("Example 4:\n");
    memdump("pihcS", (char*) &example);
    
    printf("Example 5:\n");
    memdump("sccccc", (char*) &example);
  } else if(argc == 2){
    // format in argv[1], up to 512 bytes of data from standard input.
    char data[512];
    int n = 0;
    memset(data, '\0', sizeof(data));
    while(n < sizeof(data)){
      int nn = read(0, data + n, sizeof(data) - n);
      if(nn <= 0)
        break;
      n += nn;
    }
    memdump(argv[1], data);
  } else {
    printf("Usage: memdump [format]\n");
    exit(1);
  }
  exit(0);
}


void memdump(char *fmt, char *data) {
    char *p = fmt;
    while (*p) {
        switch (*p) {
            case 'i': {   // 4 字节 → 32 位有符号整数，十进制
                int val = *(int *)data;
                printf("%d\n", val);
                data += 4;
                break;
            }
            case 'p': {   // 8 字节 → 64 位无符号整数，十六进制
                // 在 xv6（RISC-V 64）中，unsigned long 是 64 位
                unsigned long val = *(unsigned long *)data;
                printf("%lx\n", val);
                data += 8;
                break;
            }
            case 'h': {   // 2 字节 → 16 位有符号整数，十进制
                short val = *(short *)data;
                printf("%d\n", val);
                data += 2;
                break;
            }
            case 'c': {   // 1 字节 → ASCII 字符
                char c = *data;
                printf("%c\n", c);
                data += 1;
                break;
            }
            case 's': {   // 8 字节 → 字符串指针 → 打印字符串
                char *str = *(char **)data;
                printf("%s\n", str);
                data += 8;
                break;
            }
            case 'S': {   // 剩余全部数据 → 以 '\0' 结尾的字符串
                printf("%s\n", data);
                // 打印后，剩余数据已用完，直接返回
                return;
            }
            default:
                // 未知格式字符：忽略（或可跳过）
                break;
        }
        p++;
    }
}
