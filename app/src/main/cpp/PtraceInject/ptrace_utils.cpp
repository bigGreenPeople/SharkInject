#include "ptrace_utils.h"
#include <sys/wait.h>
#include <stdio.h>
#include <stdlib.h>
#include <errno.h>
#include <string.h>
#include <sys/mman.h>
#include <dlfcn.h>
#include <elf.h>
#include <sys/uio.h>
#include <unistd.h>
#include <sys/system_properties.h>
#include "PrintLog.h"
#include "lib_name.h"
#include "module_utils.h"

static int get_device_sdk_version() {
    static int sdk_ver = 0;
    if (sdk_ver <= 0) {
        char sdk_str[32] = {0};
        __system_property_get("ro.build.version.sdk", sdk_str);
        sdk_ver = atoi(sdk_str);
    }
    return sdk_ver;
}

void *get_mmap_address(pid_t pid) {
    return get_remote_func_addr(pid, kLibcPath, (void *)mmap);
}

void *get_munmap_address(pid_t pid) {
    return get_remote_func_addr(pid, kLibcPath, (void *)munmap);
}

static void *resolve_dl_symbol(pid_t pid, void *local_sym, const char *sym_name) {
    void *remote_addr = NULL;
    if (get_device_sdk_version() <= 23) {
        remote_addr = get_remote_func_addr(pid, kLinkerPath, local_sym);
    } else {
        remote_addr = get_remote_func_addr(pid, kLibdlPath, local_sym);
        if (remote_addr == NULL) {
            remote_addr = get_remote_func_addr(pid, kLinkerPath, local_sym);
        }
    }
    printf("[+] %s RemoteFuncAddr: 0x%lx\n", sym_name, (uintptr_t)remote_addr);
    return remote_addr;
}

void *get_dlopen_address(pid_t pid) {
    return resolve_dl_symbol(pid, (void *)dlopen, "dlopen");
}

void *get_dlclose_address(pid_t pid) {
    return resolve_dl_symbol(pid, (void *)dlclose, "dlclose");
}

void *get_dlsym_address(pid_t pid) {
    return resolve_dl_symbol(pid, (void *)dlsym, "dlsym");
}

void *get_dlerror_address(pid_t pid) {
    return resolve_dl_symbol(pid, (void *)dlerror, "dlerror");
}

int ptrace_attach(pid_t pid) {
    int status = 0;
    if (ptrace(PTRACE_ATTACH, pid, NULL, NULL) < 0) {
        printf("[-] ptrace attach process error, pid:%d, err:%s\n", pid, strerror(errno));
        return -1;
    }

    printf("[+] Attach process success, pid:%d\n", pid);
    if (waitpid(pid, &status, WUNTRACED) < 0) {
        printf("[-] waitpid failed after attach, pid:%d, err:%s\n", pid, strerror(errno));
        return -1;
    }
    return 0;
}

int ptrace_detach(pid_t pid) {
    if (ptrace(PTRACE_DETACH, pid, NULL, 0) < 0) {
        printf("[-] detach process error, pid:%d, err:%s\n", pid, strerror(errno));
        return -1;
    }

    printf("[+] Detach process success, pid:%d\n", pid);
    return 0;
}

int ptrace_continue(pid_t pid) {
    if (ptrace(PTRACE_CONT, pid, NULL, NULL) < 0) {
        printf("[-] ptrace continue process error, pid:%d, err:%s\n", pid, strerror(errno));
        return -1;
    }
    return 0;
}

int ptrace_getregs(pid_t pid, struct pt_regs *regs) {
#if defined(__aarch64__)
    int regset = NT_PRSTATUS;
    struct iovec ioVec;
    ioVec.iov_base = regs;
    ioVec.iov_len = sizeof(*regs);
    if (ptrace(PTRACE_GETREGSET, pid, (void *)(uintptr_t)regset, &ioVec) < 0) {
        printf("[-] ptrace_getregs failed: %s\n", strerror(errno));
        return -1;
    }
    return 0;
#else
    if (ptrace(PTRACE_GETREGS, pid, NULL, regs) < 0) {
        printf("[-] Get Regs error, pid:%d, err:%s\n", pid, strerror(errno));
        return -1;
    }
    return 0;
#endif
}

int ptrace_setregs(pid_t pid, struct pt_regs *regs) {
#if defined(__aarch64__)
    int regset = NT_PRSTATUS;
    struct iovec ioVec;
    ioVec.iov_base = regs;
    ioVec.iov_len = sizeof(*regs);
    if (ptrace(PTRACE_SETREGSET, pid, (void *)(uintptr_t)regset, &ioVec) < 0) {
        perror("[-] ptrace_setregs failed");
        return -1;
    }
    return 0;
#else
    if (ptrace(PTRACE_SETREGS, pid, NULL, regs) < 0) {
        printf("[-] Set Regs error, pid:%d, err:%s\n", pid, strerror(errno));
        return -1;
    }
    return 0;
#endif
}

long ptrace_getret(struct pt_regs *regs) {
#if defined(__i386__) || defined(__x86_64__)
    return regs->eax;
#elif defined(__arm__) || defined(__aarch64__)
    return regs->ARM_r0;
#else
    printf("Not supported Environment %s\n", __FUNCTION__);
    return 0;
#endif
}

long ptrace_getpc(struct pt_regs *regs) {
#if defined(__i386__) || defined(__x86_64__)
    return regs->eip;
#elif defined(__arm__) || defined(__aarch64__)
    return regs->ARM_pc;
#else
    printf("Not supported Environment %s\n", __FUNCTION__);
    return 0;
#endif
}

int ptrace_readdata(pid_t pid, uint8_t *pSrcBuf, uint8_t *pDestBuf, size_t size) {
    size_t nReadCount = size / sizeof(long);
    size_t nRemainCount = size % sizeof(long);
    uint8_t *pCurSrcBuf = pSrcBuf;
    uint8_t *pCurDestBuf = pDestBuf;

    for (size_t i = 0; i < nReadCount; i++) {
        errno = 0;
        long lTmpBuf = ptrace(PTRACE_PEEKTEXT, pid, pCurSrcBuf, 0);
        if (errno != 0) {
            printf("[-] Read Remote Memory error at 0x%lx: %s\n", (uintptr_t)pCurSrcBuf, strerror(errno));
            return -1;
        }
        memcpy(pCurDestBuf, &lTmpBuf, sizeof(long));
        pCurSrcBuf += sizeof(long);
        pCurDestBuf += sizeof(long);
    }

    if (nRemainCount > 0) {
        errno = 0;
        long lTmpBuf = ptrace(PTRACE_PEEKTEXT, pid, pCurSrcBuf, 0);
        if (errno != 0) {
            printf("[-] Read Remote Memory error at 0x%lx: %s\n", (uintptr_t)pCurSrcBuf, strerror(errno));
            return -1;
        }
        memcpy(pCurDestBuf, &lTmpBuf, nRemainCount);
    }

    return 0;
}

int ptrace_writedata(pid_t pid, uint8_t *pWriteAddr, const uint8_t *pWriteData, size_t size) {
    size_t nWriteCount = size / sizeof(long);
    size_t nRemainCount = size % sizeof(long);
    const uint8_t *pCurSrcBuf = pWriteData;
    uint8_t *pCurDestBuf = pWriteAddr;

    for (size_t i = 0; i < nWriteCount; i++) {
        long lTmpBuf = 0;
        memcpy(&lTmpBuf, pCurSrcBuf, sizeof(long));
        if (ptrace(PTRACE_POKETEXT, pid, (void *)pCurDestBuf, (void *)lTmpBuf) < 0) {
            printf("[-] Write Remote Memory error, MemoryAddr:0x%lx, err:%s\n",
                   (uintptr_t)pCurDestBuf, strerror(errno));
            return -1;
        }
        pCurSrcBuf += sizeof(long);
        pCurDestBuf += sizeof(long);
    }

    if (nRemainCount > 0) {
        errno = 0;
        long lTmpBuf = ptrace(PTRACE_PEEKTEXT, pid, pCurDestBuf, NULL);
        if (errno != 0) {
            printf("[-] Peek before write error, MemoryAddr:0x%lx, err:%s\n",
                   (uintptr_t)pCurDestBuf, strerror(errno));
            return -1;
        }
        memcpy(&lTmpBuf, pCurSrcBuf, nRemainCount);
        if (ptrace(PTRACE_POKETEXT, pid, (void *)pCurDestBuf, (void *)lTmpBuf) < 0) {
            printf("[-] Write Remote Memory Tail error, MemoryAddr:0x%lx, err:%s\n",
                   (uintptr_t)pCurDestBuf, strerror(errno));
            return -1;
        }
    }

    return 0;
}

static int wait_for_remote_call_stop(pid_t pid, uintptr_t expected_return_addr) {
    int stat = 0;
    while (true) {
        if (waitpid(pid, &stat, WUNTRACED) < 0) {
            printf("[-] waitpid failed during ptrace_call: %s\n", strerror(errno));
            return -1;
        }
        if (WIFSTOPPED(stat)) {
            int sig = WSTOPSIG(stat);
            if (sig == SIGSEGV || sig == SIGILL || sig == SIGBUS) {
                return 0;
            }
            // 如果是其他非致命信号，继续执行
            if (ptrace_continue(pid) == -1) {
                return -1;
            }
        } else {
            printf("[-] Target process exited or terminated unexpectedly, status=0x%x\n", stat);
            return -1;
        }
    }
}

int ptrace_call(pid_t pid, uintptr_t ExecuteAddr, long *parameters, long num_params,
                struct pt_regs *regs) {
    if (ExecuteAddr == 0) {
        printf("[-] ExecuteAddr is NULL!\n");
        return -1;
    }

#if defined(__i386__)
    regs->esp -= num_params * sizeof(long);
    if (ptrace_writedata(pid, (uint8_t *)regs->esp, (const uint8_t *)parameters,
                         num_params * sizeof(long)) != 0) {
        return -1;
    }

    long ret_addr = 0x0;
    regs->esp -= sizeof(long);
    if (ptrace_writedata(pid, (uint8_t *)regs->esp, (const uint8_t *)&ret_addr,
                         sizeof(ret_addr)) != 0) {
        return -1;
    }

    regs->eip = ExecuteAddr;

    if (ptrace_setregs(pid, regs) == -1 || ptrace_continue(pid) == -1) {
        printf("[-] ptrace set regs or continue error, pid:%d\n", pid);
        return -1;
    }

    if (wait_for_remote_call_stop(pid, (uintptr_t)ret_addr) != 0) {
        return -1;
    }

    if (ptrace_getregs(pid, regs) == -1) {
        printf("[-] After call getregs error\n");
        return -1;
    }
#elif defined(__x86_64__)
    int num_param_registers = 6;
    if (num_params > 0) regs->rdi = parameters[0];
    if (num_params > 1) regs->rsi = parameters[1];
    if (num_params > 2) regs->rdx = parameters[2];
    if (num_params > 3) regs->rcx = parameters[3];
    if (num_params > 4) regs->r8 = parameters[4];
    if (num_params > 5) regs->r9 = parameters[5];

    if (num_param_registers < num_params) {
        size_t stack_params = (size_t)(num_params - num_param_registers);
        regs->esp -= stack_params * sizeof(long);
        regs->esp &= ~0xFUL; // 16字节对齐
        if (ptrace_writedata(pid, (uint8_t *)regs->esp,
                             (const uint8_t *)&parameters[num_param_registers],
                             stack_params * sizeof(long)) != 0) {
            return -1;
        }
    } else {
        regs->esp &= ~0xFUL;
    }

    long ret_addr = 0x0;
    regs->esp -= sizeof(long);
    if (ptrace_writedata(pid, (uint8_t *)regs->esp, (const uint8_t *)&ret_addr,
                         sizeof(ret_addr)) != 0) {
        return -1;
    }

    regs->eip = ExecuteAddr;

    if (ptrace_setregs(pid, regs) == -1 || ptrace_continue(pid) == -1) {
        printf("[-] ptrace set regs or continue error, pid:%d\n", pid);
        return -1;
    }

    if (wait_for_remote_call_stop(pid, (uintptr_t)ret_addr) != 0) {
        return -1;
    }

    if (ptrace_getregs(pid, regs) == -1) {
        printf("[-] After call getregs error\n");
        return -1;
    }
#elif defined(__arm__) || defined(__aarch64__)
#if defined(__arm__)
    int num_param_registers = 4;
#elif defined(__aarch64__)
    int num_param_registers = 8;
#endif
    int i = 0;
    for (i = 0; i < num_params && i < num_param_registers; i++) {
        regs->uregs[i] = parameters[i];
    }

    if (i < num_params) {
        size_t stack_bytes = (size_t)(num_params - i) * sizeof(long);
        // AArch64 要求 SP 必须保持 16 字节对齐
        size_t aligned_bytes = (stack_bytes + 15) & ~((size_t)15);
        regs->ARM_sp -= aligned_bytes;
        if (ptrace_writedata(pid, (uint8_t *)(regs->ARM_sp), (const uint8_t *)&parameters[i],
                             stack_bytes) == -1) {
            return -1;
        }
    }

    regs->ARM_pc = ExecuteAddr;
#if defined(__arm__)
    // 仅 32 位 ARM 需要区分 Thumb 模式（最低位为 1）并设置 CPSR 的 T 位
    if (regs->ARM_pc & 1) {
        regs->ARM_pc &= (~1u);
        regs->ARM_cpsr |= CPSR_T_MASK;
    } else {
        regs->ARM_cpsr &= ~CPSR_T_MASK;
    }
#endif

    // Android 7.0+ 会检查返回地址 LR 是否位于合法模块空间，将 LR 设为远程 libc.so 的 ELF 头基址（不可执行或产生异常停止）
    long lr_val = 0;
    if (get_device_sdk_version() > 23) {
        lr_val = (long)get_module_base_addr(pid, kLibcPath);
    }
    regs->ARM_lr = lr_val;

    if (ptrace_setregs(pid, regs) == -1 || ptrace_continue(pid) == -1) {
        printf("[-] ptrace set regs or continue error, pid:%d\n", pid);
        return -1;
    }

    if (wait_for_remote_call_stop(pid, (uintptr_t)lr_val) != 0) {
        return -1;
    }

    if (ptrace_getregs(pid, regs) == -1) {
        printf("[-] After call getregs error\n");
        return -1;
    }
#else
    printf("Not supported Environment %s\n", __FUNCTION__);
    return -1;
#endif
    return 0;
}

void dump_registers(struct pt_regs *regs) {
#if defined(__i386__)
    printf("X86 eax:%08lx, ebx:%08lx, ecx:%08lx, edx:%08lx, eip:%08lx, esp:%08lx\n",
           (unsigned long)regs->eax, (unsigned long)regs->ebx, (unsigned long)regs->ecx,
           (unsigned long)regs->edx, (unsigned long)regs->eip, (unsigned long)regs->esp);
#elif defined(__arm__)
    printf("ARM r0:0x%08lX, r1:0x%08lX, r2:0x%08lX, r3:0x%08lX, sp:0x%08lX, lr:0x%08lX, pc:0x%08lX, cpsr:0x%08lX\n",
           (unsigned long)regs->ARM_r0, (unsigned long)regs->ARM_r1, (unsigned long)regs->ARM_r2,
           (unsigned long)regs->ARM_r3, (unsigned long)regs->ARM_sp, (unsigned long)regs->ARM_lr,
           (unsigned long)regs->ARM_pc, (unsigned long)regs->ARM_cpsr);
#elif defined(__aarch64__)
    printf("AARCH64 x0:%016llx, x1:%016llx, x2:%016llx, x3:%016llx, lr:%016llx, sp:%016llx, pc:%016llx, pstate:%016llx\n",
           (unsigned long long)regs->regs[0], (unsigned long long)regs->regs[1],
           (unsigned long long)regs->regs[2], (unsigned long long)regs->regs[3],
           (unsigned long long)regs->regs[30], (unsigned long long)regs->sp,
           (unsigned long long)regs->pc, (unsigned long long)regs->pstate);
#elif defined(__x86_64__)
    printf("X86_64 rax:0x%llX, rdi:0x%llX, rsi:0x%llX, rdx:0x%llX, rip:0x%llX, rsp:0x%llX\n",
           (unsigned long long)regs->rax, (unsigned long long)regs->rdi,
           (unsigned long long)regs->rsi, (unsigned long long)regs->rdx,
           (unsigned long long)regs->rip, (unsigned long long)regs->rsp);
#endif
}
