#include "module_utils.h"
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <dirent.h>
#include <unistd.h>
#include <fcntl.h>
#include <ctype.h>
#include <sys/syscall.h>
#include <sys/stat.h>
#include "PrintLog.h"

#define MAX_PATH_LEN 512

/**
 * 在指定进程中搜索对应模块的基址
 * 支持完整路径匹配或库文件名匹配（兼容 Android 10+ APEX 路径变化）
 */
void *get_module_base_addr(pid_t pid, const char *module_name) {
    if (module_name == NULL || module_name[0] == '\0') {
        return NULL;
    }

    char map_file_path[64] = {0};
    if (pid < 0) {
        snprintf(map_file_path, sizeof(map_file_path), "/proc/self/maps");
    } else {
        snprintf(map_file_path, sizeof(map_file_path), "/proc/%d/maps", pid);
    }

    FILE *fp = fopen(map_file_path, "r");
    if (fp == NULL) {
        LOGE("Failed to open %s: %s", map_file_path, strerror(errno));
        return NULL;
    }

    const char *base_name = strrchr(module_name, '/');
    base_name = (base_name != NULL) ? (base_name + 1) : module_name;

    unsigned long module_base_addr = 0;
    char line[1024] = {0};

    while (fgets(line, sizeof(line), fp) != NULL) {
        // 优先匹配完整路径，其次匹配带斜杠结尾的文件名（防止匹配到前缀相同的其他库）
        bool matched = (strstr(line, module_name) != NULL);
        if (!matched && base_name[0] != '\0') {
            char pattern[128] = {0};
            snprintf(pattern, sizeof(pattern), "/%s", base_name);
            char *pos = strstr(line, pattern);
            if (pos != NULL) {
                char next_ch = pos[strlen(pattern)];
                if (next_ch == '\0' || next_ch == '\n' || next_ch == '\r' || isspace((unsigned char)next_ch)) {
                    matched = true;
                }
            }
        }

        if (matched) {
            module_base_addr = strtoul(line, NULL, 16);
            if (module_base_addr == 0x8000) {
                module_base_addr = 0;
            }
            break;
        }
    }

    fclose(fp);
    return (void *)module_base_addr;
}

/**
 * 计算远程进程与当前进程共享模块中某个函数的远程地址
 */
void *get_remote_func_addr(pid_t pid, const char *module_name, void *local_func_addr) {
    if (local_func_addr == NULL) {
        return NULL;
    }

    void *local_module_addr = get_module_base_addr(-1, module_name);
    void *remote_module_addr = get_module_base_addr(pid, module_name);

    if (local_module_addr == NULL || remote_module_addr == NULL) {
        LOGE("[get_remote_func_addr] Failed for %s: local_base=%p, remote_base=%p",
             module_name, local_module_addr, remote_module_addr);
        return NULL;
    }

    void *remote_func_addr = (void *)((uintptr_t)local_func_addr - (uintptr_t)local_module_addr +
                                      (uintptr_t)remote_module_addr);

    LOGI("[get_remote_func_addr] module=%s, local_base=%p, remote_base=%p, local_fn=%p, remote_fn=%p",
         module_name, local_module_addr, remote_module_addr, local_func_addr, remote_func_addr);
    return remote_func_addr;
}

/**
 * 通过进程名称精确查找进程 PID
 */
pid_t find_pid_by_name(const char *process_name) {
    if (process_name == NULL || process_name[0] == '\0') {
        return -1;
    }

    DIR *dir = opendir("/proc");
    if (dir == NULL) {
        return -1;
    }

    pid_t target_pid = -1;
    struct dirent *entry = NULL;

    while ((entry = readdir(dir)) != NULL) {
        int pid = atoi(entry->d_name);
        if (pid <= 0) {
            continue;
        }

        char cmdline_path[64] = {0};
        snprintf(cmdline_path, sizeof(cmdline_path), "/proc/%d/cmdline", pid);

        FILE *fp = fopen(cmdline_path, "r");
        if (fp == NULL) {
            continue;
        }

        char cmdline[MAX_PATH_LEN] = {0};
        size_t n = fread(cmdline, 1, sizeof(cmdline) - 1, fp);
        fclose(fp);

        if (n > 0) {
            cmdline[n] = '\0';
            // /proc/<pid>/cmdline 以 '\0' 分隔参数，第一个字符串即进程主名称
            // 去除可能存在的换行或空白符
            char proc_name[MAX_PATH_LEN] = {0};
            sscanf(cmdline, "%511s", proc_name);
            if (strcmp(process_name, proc_name) == 0) {
                target_pid = (pid_t)pid;
                LOGI("Found process %s with pid %d", proc_name, target_pid);
                break;
            }
        }
    }

    closedir(dir);
    return target_pid;
}

bool get_pid_by_name(pid_t *pid, const char *task_name) {
    if (pid == NULL) {
        return false;
    }
    pid_t found = find_pid_by_name(task_name);
    if (found > 0) {
        *pid = found;
        return true;
    }
    return false;
}

/**
 * 修改文件的 SELinux 安全上下文（如 u:object_r:system_file:s0），避免目标进程 dlopen 被 SELinux 拦截
 */
int set_selinux_context(const char *path, const char *context) {
    if (path == NULL || context == NULL) {
        return -1;
    }
    if (access("/sys/fs/selinux", F_OK) == -1) {
        return 0;
    }
    return (int)syscall(__NR_setxattr, path, "security.selinux", context, strlen(context) + 1, 0);
}

/**
 * 判断包名是否仅包含合法字符（防止命令注入）
 */
static bool is_valid_package_name(const char *pkg_name) {
    if (pkg_name == NULL || pkg_name[0] == '\0') {
        return false;
    }
    for (const char *p = pkg_name; *p != '\0'; ++p) {
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_') {
            return false;
        }
    }
    return true;
}

/**
 * 获取应用的启动 MAIN Activity
 */
bool get_app_start_activity(const char *pkg_name, char *start_activity_name, size_t max_len) {
    if (!is_valid_package_name(pkg_name) || start_activity_name == NULL || max_len == 0) {
        return false;
    }
    start_activity_name[0] = '\0';

    char cmd[256] = {0};
    snprintf(cmd, sizeof(cmd), "cmd package resolve-activity --brief %s 2>/dev/null", pkg_name);

    FILE *fp = popen(cmd, "r");
    if (fp != NULL) {
        char line[256] = {0};
        while (fgets(line, sizeof(line), fp) != NULL) {
            // 去除末尾换行
            line[strcspn(line, "\r\n")] = '\0';
            if (strchr(line, '/') != NULL && strstr(line, pkg_name) != NULL) {
                snprintf(start_activity_name, max_len, "%s", line);
            }
        }
        pclose(fp);
        if (start_activity_name[0] != '\0') {
            return true;
        }
    }

    // 兼容旧版 Android：回退到 dumpsys package 解析
    snprintf(cmd, sizeof(cmd), "dumpsys package %s", pkg_name);
    fp = popen(cmd, "r");
    if (fp == NULL) {
        return false;
    }

    char line[1024] = {0};
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (strstr(line, "android.intent.action.MAIN") != NULL) {
            if (fgets(line, sizeof(line), fp) != NULL) {
                char *saveptr = NULL;
                char *token = strtok_r(line, " \t\r\n", &saveptr);
                int index = 1;
                while (token != NULL) {
                    if (index == 2) {
                        snprintf(start_activity_name, max_len, "%s", token);
                        break;
                    }
                    index++;
                    token = strtok_r(NULL, " \t\r\n", &saveptr);
                }
            }
            break;
        }
    }

    pclose(fp);
    return start_activity_name[0] != '\0';
}

/**
 * 启动目标 App
 */
bool start_app(const char *pkg_name) {
    if (!is_valid_package_name(pkg_name)) {
        printf("[-] Invalid package name: %s\n", pkg_name ? pkg_name : "NULL");
        return false;
    }

    char start_activity[256] = {0};
    if (get_app_start_activity(pkg_name, start_activity, sizeof(start_activity))) {
        char start_cmd[512] = {0};
        snprintf(start_cmd, sizeof(start_cmd), "am start -n %s", start_activity);
        printf("[+] Starting app: %s\n", start_cmd);
        return system(start_cmd) == 0;
    }

    // 回退使用 monkey 启动
    char monkey_cmd[512] = {0};
    snprintf(monkey_cmd, sizeof(monkey_cmd),
             "monkey -p %s -c android.intent.category.LAUNCHER 1 >/dev/null 2>&1", pkg_name);
    printf("[+] Starting app via monkey: %s\n", pkg_name);
    return system(monkey_cmd) == 0;
}
