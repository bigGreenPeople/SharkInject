#include "PtraceInject.h"
#include <stdio.h>
#include <stdlib.h>
#include <sys/wait.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <unistd.h>
#include "PrintLog.h"
#include "ptrace_utils.h"
#include "module_utils.h"

#define REMOTE_MAP_SIZE 0x4000

/**
 * 通过 ptrace 远程调用 mmap / dlopen / dlsym 将指定 SO 模块注入到远程目标进程并执行其入口函数
 *
 * @param pid           远程目标进程的 PID
 * @param lib_path      待注入的动态库在设备上的绝对路径（如 "/data/local/tmp/libLoadModule.so"）
 * @param function_name 注入成功后要在该动态库中查找并调用的入口函数名称（如 "entry"）
 * @param parameter     传递给该入口函数的字符串参数（如待加载的 Dex 路径 "/data/local/tmp/classes.dex"）
 * @return              注入并调用成功返回 0；任一步骤失败返回 -1
 */
int inject_remote_process(pid_t pid, const char *lib_path, const char *function_name,
                          const char *parameter) {
    if (pid <= 0 || lib_path == NULL || function_name == NULL || parameter == NULL) {
        printf("[-] Invalid arguments for inject_remote_process\n");
        return -1;
    }

    size_t lib_len = strlen(lib_path) + 1;
    size_t func_len = strlen(function_name) + 1;
    size_t param_len = strlen(parameter) + 1;
    if (lib_len + func_len + param_len + 16 > REMOTE_MAP_SIZE) {
        printf("[-] Payload strings exceed remote mapped buffer size (%d bytes)\n", REMOTE_MAP_SIZE);
        return -1;
    }

    // 尝试将待注入的 SO 设置为 system_file 上下文，降低 SELinux 拦截概率
    set_selinux_context(lib_path, "u:object_r:system_file:s0");

    if (ptrace_attach(pid) != 0) {
        return -1;
    }

    int iRet = -1;
    long parameters[6] = {0};

    do {
        struct pt_regs CurrentRegs, OriginalRegs;
        if (ptrace_getregs(pid, &CurrentRegs) != 0) {
            break;
        }
        memcpy(&OriginalRegs, &CurrentRegs, sizeof(CurrentRegs));

        void *mmap_addr = get_mmap_address(pid);
        if (mmap_addr == NULL) {
            printf("[-] Failed to resolve remote mmap address\n");
            break;
        }
        printf("[+] mmap RemoteFuncAddr: %p\n", mmap_addr);

        // 1. 远程调用 mmap 分配可读可写内存（无需 PROT_EXEC，避免触发 W^X / SELinux execmem 限制）
        parameters[0] = 0;
        parameters[1] = REMOTE_MAP_SIZE;
        parameters[2] = PROT_READ | PROT_WRITE;
        parameters[3] = MAP_ANONYMOUS | MAP_PRIVATE;
        parameters[4] = -1;
        parameters[5] = 0;

        if (ptrace_call(pid, (uintptr_t)mmap_addr, parameters, 6, &CurrentRegs) == -1) {
            printf("[-] Call Remote mmap Func Failed, err:%s\n", strerror(errno));
            break;
        }

        void *remote_map_addr = (void *)ptrace_getret(&CurrentRegs);
        if (remote_map_addr == NULL || remote_map_addr == MAP_FAILED) {
            printf("[-] Remote mmap returned invalid address: %p\n", remote_map_addr);
            break;
        }
        printf("[+] Remote Process Map Memory Addr: %p\n", remote_map_addr);

        // 2. 获取远程 dlopen / dlsym / dlerror 地址
        void *dlopen_addr = get_dlopen_address(pid);
        void *dlsym_addr = get_dlsym_address(pid);
        void *dlerror_addr = get_dlerror_address(pid);
        if (dlopen_addr == NULL || dlsym_addr == NULL) {
            printf("[-] Failed to resolve remote dlopen/dlsym addresses\n");
            break;
        }

        // 计算远程缓冲区内的三段字符串偏移：[lib_path][\0][function_name][\0][parameter][\0]
        uint8_t *remote_lib_path = (uint8_t *)remote_map_addr;
        uint8_t *remote_func_name = remote_lib_path + lib_len;
        uint8_t *remote_param_str = remote_func_name + func_len;

        // 3. 写入 SO 路径并调用 dlopen
        if (ptrace_writedata(pid, remote_lib_path, (const uint8_t *)lib_path, lib_len) == -1) {
            printf("[-] Write lib_path:%s to RemoteProcess error\n", lib_path);
            break;
        }

        parameters[0] = (uintptr_t)remote_lib_path;
        parameters[1] = RTLD_NOW | RTLD_GLOBAL;

        if (ptrace_call(pid, (uintptr_t)dlopen_addr, parameters, 2, &CurrentRegs) == -1) {
            printf("[-] Call Remote dlopen Func Failed\n");
            break;
        }

        void *remote_module_handle = (void *)ptrace_getret(&CurrentRegs);
        printf("[+] ptrace_call dlopen returned handle: %p\n", remote_module_handle);

        if (remote_module_handle == NULL) {
            printf("[-] dlopen failed in target process\n");
            if (dlerror_addr != NULL &&
                ptrace_call(pid, (uintptr_t)dlerror_addr, parameters, 0, &CurrentRegs) != -1) {
                char *remote_err = (char *)ptrace_getret(&CurrentRegs);
                if (remote_err != NULL) {
                    char local_err[1024] = {0};
                    ptrace_readdata(pid, (uint8_t *)remote_err, (uint8_t *)local_err, sizeof(local_err) - 1);
                    printf("[-] dlopen error detail: %s\n", local_err);
                }
            }
            break;
        }

        // 4. 写入入口函数名并调用 dlsym
        if (ptrace_writedata(pid, remote_func_name, (const uint8_t *)function_name, func_len) == -1) {
            printf("[-] Write function_name:%s to RemoteProcess error\n", function_name);
            break;
        }

        parameters[0] = (uintptr_t)remote_module_handle;
        parameters[1] = (uintptr_t)remote_func_name;

        if (ptrace_call(pid, (uintptr_t)dlsym_addr, parameters, 2, &CurrentRegs) == -1) {
            printf("[-] Call Remote dlsym Func Failed\n");
            break;
        }

        void *remote_entry_addr = (void *)ptrace_getret(&CurrentRegs);
        printf("[+] ptrace_call dlsym success, Remote entry addr: %p\n", remote_entry_addr);
        if (remote_entry_addr == NULL) {
            printf("[-] Failed to find symbol '%s' in injected library\n", function_name);
            break;
        }

        // 5. 写入入口函数参数（Dex 路径）并调用 entry(dex_path)
        if (ptrace_writedata(pid, remote_param_str, (const uint8_t *)parameter, param_len) == -1) {
            printf("[-] Write parameter to RemoteProcess error\n");
            break;
        }

        parameters[0] = (uintptr_t)remote_param_str;
        if (ptrace_call(pid, (uintptr_t)remote_entry_addr, parameters, 1, &CurrentRegs) == -1) {
            printf("[-] Call Remote injected entry Func Failed\n");
            break;
        }

        // 6. 恢复目标进程原始寄存器状态
        if (ptrace_setregs(pid, &OriginalRegs) == -1) {
            printf("[-] Recover regs failed\n");
            break;
        }
        printf("[+] Recover Regs Success\n");
        iRet = 0;
    } while (false);

    ptrace_detach(pid);
    return iRet;
}

/**
 * 注入器命令行运行配置结构体
 */
struct InjectorConfig {
    pid_t pid;               // 目标进程 PID
    char lib_path[4096];     // 待注入的动态库路径 (默认: ./libLoadModule.so)
    char dex_path[4096];     // 待加载的 Dex 文件路径 (默认: ./classes.dex)
    const char *entry_func;  // 注入动态库后调用的导出入口函数名 (默认: "entry")
};

/**
 * 打印命令行工具的参数使用说明
 *
 * @param prog_name 当前可执行程序名称 (argv[0])
 */
static void print_usage(const char *prog_name) {
    printf("Usage: %s [-f] [-n <package_name> | -p <pid>] [-so <so_path>] [-d <dex_path>]\n", prog_name);
    printf("  -f              Start target app before injection (requires -n)\n");
    printf("  -n <pkg_name>   Target application package name\n");
    printf("  -p <pid>        Target process PID\n");
    printf("  -so <so_path>   Path to injected shared library (default: ./libLoadModule.so)\n");
    printf("  -d <dex_path>   Path to injected dex file (default: ./classes.dex)\n");
}

/**
 * 初始化注入器的默认路径配置（默认从当前工作目录读取 libLoadModule.so 和 classes.dex）
 *
 * @param cfg [输出参数] 指向 InjectorConfig 配置结构体的指针
 * @return    初始化成功返回 true；获取当前目录失败返回 false
 */
static bool init_default_paths(struct InjectorConfig *cfg) {
    char cwd[4096] = {0};
    if (realpath("./", cwd) == NULL) {
        perror("[-] realpath failed");
        return false;
    }
    snprintf(cfg->lib_path, sizeof(cfg->lib_path), "%s/libLoadModule.so", cwd);
    snprintf(cfg->dex_path, sizeof(cfg->dex_path), "%s/classes.dex", cwd);
    cfg->entry_func = "entry";
    cfg->pid = 0;
    return true;
}

/**
 * 解析命令行参数并执行完整的目标进程定位、应用启动与远程注入流程
 *
 * @param argc 命令行参数个数
 * @param argv 命令行参数字符串数组
 * @return     执行成功返回 0；参数错误或注入失败返回 -1
 */
int run_injector_cli(int argc, char *argv[]) {
    struct InjectorConfig cfg;
    if (!init_default_paths(&cfg)) {
        return -1;
    }

    const char *pkg_name = NULL;
    const char *custom_so = NULL;
    const char *custom_dex = NULL;
    bool start_app_flag = false;

    // 第一遍独立解析所有参数，消除选项顺序依赖（如 `-n xxx -f` 与 `-f -n xxx` 均有效）
    for (int i = 1; i < argc; i++) {
        if (strcmp("-p", argv[i]) == 0) {
            if (i + 1 >= argc) {
                printf("[-] Missing parameter for -p\n");
                print_usage(argv[0]);
                return -1;
            }
            cfg.pid = (pid_t)atoi(argv[++i]);
        } else if (strcmp("-n", argv[i]) == 0) {
            if (i + 1 >= argc) {
                printf("[-] Missing parameter for -n\n");
                print_usage(argv[0]);
                return -1;
            }
            pkg_name = argv[++i];
        } else if (strcmp("-so", argv[i]) == 0) {
            if (i + 1 >= argc) {
                printf("[-] Missing parameter for -so\n");
                print_usage(argv[0]);
                return -1;
            }
            custom_so = argv[++i];
        } else if (strcmp("-d", argv[i]) == 0) {
            if (i + 1 >= argc) {
                printf("[-] Missing parameter for -d\n");
                print_usage(argv[0]);
                return -1;
            }
            custom_dex = argv[++i];
        } else if (strcmp("-f", argv[i]) == 0) {
            start_app_flag = true;
        } else if (strcmp("-h", argv[i]) == 0 || strcmp("--help", argv[i]) == 0) {
            print_usage(argv[0]);
            return 0;
        }
    }

    if (custom_so != NULL) {
        snprintf(cfg.lib_path, sizeof(cfg.lib_path), "%s", custom_so);
    }
    if (custom_dex != NULL) {
        snprintf(cfg.dex_path, sizeof(cfg.dex_path), "%s", custom_dex);
    }

    if (pkg_name != NULL) {
        printf("[+] Target package name: %s\n", pkg_name);
        if (start_app_flag) {
            start_app(pkg_name);
            // 轮询等待目标进程启动（最多等待 5 秒）
            for (int retry = 0; retry < 25; retry++) {
                if (get_pid_by_name(&cfg.pid, pkg_name) && cfg.pid > 0) {
                    break;
                }
                usleep(200 * 1000);
            }
        } else {
            get_pid_by_name(&cfg.pid, pkg_name);
        }
    }

    if (cfg.pid <= 0) {
        printf("[-] Target process not found!\n");
        print_usage(argv[0]);
        return -1;
    }

    printf("[+] Target PID: %d\n", cfg.pid);
    printf("[+] Injected SO: %s\n", cfg.lib_path);
    printf("[+] Injected DEX: %s\n", cfg.dex_path);

    return inject_remote_process(cfg.pid, cfg.lib_path, cfg.entry_func, cfg.dex_path);
}
