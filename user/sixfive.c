#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"

int is_sep(char c) {
    char seps[] = " -\r\t\n./,";   // 空格和逗号也作为分隔符
    return strchr(seps, c) != 0;
}

void process_file(char *fname) {
    int fd = open(fname, 0);
    if(fd < 0) {
        fprintf(2, "sixfive: open %s failed\n", fname);
        return;
    }

    char buf[512];
    int num = 0;
    int read_len;
    int valid = 1;          // 文件开头视为分隔符，所以有效

    while((read_len = read(fd, buf, sizeof(buf))) > 0) {
        for(int i = 0; i < read_len; i++) {
            char c = buf[i];

            if(c >= '0' && c <= '9') {
                if(valid) {
                    num = num * 10 + (c - '0');
                }
                // 注意：数字内部不改变 valid，保持原样
            } else if(is_sep(c)) {
                // 遇到分隔符：输出合法的数字
                if(num > 0 && (num % 5 == 0 || num % 6 == 0)) {
                    printf("%d\n", num);
                }
                num = 0;
                valid = 1;          // 分隔符后可以开始新数字
            } else {
                // 其他字符（字母等）：丢弃当前数字，并标记无效
                num = 0;
                valid = 0;
            }
        }
    }

    // 文件结尾视为分隔符
    if(num > 0 && (num % 5 == 0 || num % 6 == 0)) {
        printf("%d\n", num);
    }
    close(fd);
}

int main(int argc, char *argv[]) {
    if(argc < 2) {
        fprintf(2, "usage: sixfive file1 [file2...]\n");
        exit(1);
    }
    for(int i = 1; i < argc; i++) {
        process_file(argv[i]);
    }
    exit(0);
}