#include "kernel/types.h"
#include "kernel/stat.h"
#include "user/user.h"
#include "kernel/fs.h"
#include "kernel/param.h"

// 严格判断文件名完全相等
int name_match(char *filename, char *target)
{
    return strcmp(filename, target) == 0;
}

void concat_path(char *dst, char *parent, char *name)
{
    strcpy(dst, parent);
    int len = strlen(dst);
    dst[len] = '/';
    strcpy(dst + len + 1, name);
}

void find(char *dir, char *target, char **exec_argv, int exec_argc)
{
    char fullpath[512];
    int fd = open(dir, 0);
    if(fd < 0) return;

    struct dirent entry;
    while(read(fd, &entry, sizeof(entry)) == sizeof(entry)){
        if(entry.inum == 0) continue;
        if(strcmp(entry.name, ".") == 0 || strcmp(entry.name, "..") == 0)
            continue;

        concat_path(fullpath, dir, entry.name);
        struct stat st;
        stat(fullpath, &st);

        // 仅文件名完全等于 target 才处理
        if(name_match(entry.name, target)){
            if(exec_argc == 0){
                printf("%s\n", fullpath);
            } else {
                char *new_argv[MAXARG];
                int i;
                for(i = 0; i < exec_argc; i++){
                    new_argv[i] = exec_argv[i];
                }
                new_argv[exec_argc] = fullpath;
                new_argv[exec_argc + 1] = 0;

                int pid = fork();
                if(pid == 0){
                    exec(new_argv[0], new_argv);
                    exit(1);
                } else {
                    wait(0);
                }
            }
        }
        // 仅目录递归
        if(st.type == T_DIR){
            find(fullpath, target, exec_argv, exec_argc);
        }
    }
    close(fd);
}

int main(int argc, char *argv[])
{
    char dir_buf[512];
    char *search_target;
    char *exec_args[MAXARG];
    int exec_cnt = 0;

    if(argc == 2){
        strcpy(dir_buf, ".");
        search_target = argv[1];
    } else if(argc >= 4 && strcmp(argv[3], "-exec") == 0){
        strcpy(dir_buf, argv[1]);
        search_target = argv[2];
        for(int i = 4; i < argc; i++){
            exec_args[exec_cnt++] = argv[i];
        }
    } else if(argc == 3){
        strcpy(dir_buf, argv[1]);
        search_target = argv[2];
    } else {
        fprintf(2, "usage: find [dir] filename [-exec cmd args...]\n");
        exit(1);
    }

    find(dir_buf, search_target, exec_args, exec_cnt);
    exit(0);
}