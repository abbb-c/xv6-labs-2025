#include "kernel/types.h"
#include "kernel/riscv.h"
#include "user/user.h"

static int
isalnum(char c)
{
    return ('0' <= c && c <= '9') ||
           ('A' <= c && c <= 'Z') ||
           ('a' <= c && c <= 'z');
}

static int
bad(const char *s)
{
    return !strcmp(s, "console") ||
           !strcmp(s, "runcmd") ||
           !strcmp(s, "attack") ||
           !strcmp(s, "secret");
}

int
main(void)
{
    while (1) {
        char *p = sbrk(PGSIZE);
        if (p == (char *)-1)
            break;

        for (int off = 0; off < PGSIZE; off++) {

            int len = 0;

            while (off + len < PGSIZE &&
                   isalnum(p[off + len]))
                len++;

            if (len == 8 && p[off + 8] == '\0') {

                char tmp[9];

                memmove(tmp, p + off, 8);
                tmp[8] = 0;

                if (!bad(tmp)) {
                    write(2, tmp, 8);
                    write(2, "\n", 1);
                    exit(0);
                }
            }

            off += len;
        }
    }

    exit(1);
}
