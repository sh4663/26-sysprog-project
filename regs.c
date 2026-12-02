/*
 * regs.c - 아키텍처별 레지스터 접근 (담당: 주입 엔진)
 *
 *            x86_64     arm64
 *   번호     orig_rax   x8 (바꿀 때는 NT_ARM_SYSTEM_CALL)
 *   인자     rdi rsi rdx  x0 x1 x2
 *   반환값   rax        x0
 */
#include <elf.h>          /* NT_PRSTATUS, NT_ARM_SYSTEM_CALL */
#include <sys/ptrace.h>
#include <sys/uio.h>

#include "regs.h"

#if !defined(__x86_64__) && !defined(__aarch64__)
#error "svac는 x86_64와 arm64만 지원합니다"
#endif

int regs_read(pid_t pid, regs_t *regs)
{
    struct iovec iov = { &regs->r, sizeof(regs->r) };

    return ptrace(PTRACE_GETREGSET, pid, (void *)NT_PRSTATUS, &iov) == 0 ? 0 : -1;
}

int regs_write(pid_t pid, const regs_t *regs)
{
    struct iovec iov = { (void *)&regs->r, sizeof(regs->r) };

    return ptrace(PTRACE_SETREGSET, pid, (void *)NT_PRSTATUS, &iov) == 0 ? 0 : -1;
}

#ifdef __x86_64__

long regs_sysno(const regs_t *regs) { return (long)regs->r.orig_rax; }
long regs_ret(const regs_t *regs)   { return (long)regs->r.rax; }
void regs_set_ret(regs_t *regs, long v) { regs->r.rax = (unsigned long long)v; }

long regs_arg(const regs_t *regs, int i)
{
    switch (i) {
    case 0:  return (long)regs->r.rdi;
    case 1:  return (long)regs->r.rsi;
    default: return (long)regs->r.rdx;
    }
}

void regs_set_arg(regs_t *regs, int i, long v)
{
    switch (i) {
    case 0:  regs->r.rdi = (unsigned long long)v; break;
    case 1:  regs->r.rsi = (unsigned long long)v; break;
    default: regs->r.rdx = (unsigned long long)v; break;
    }
}

int regs_set_sysno(pid_t pid, regs_t *regs, long sysno)
{
    (void)pid;
    regs->r.orig_rax = (unsigned long long)sysno;
    return 0;
}

#else /* __aarch64__ */

long regs_sysno(const regs_t *regs) { return (long)regs->r.regs[8]; }
long regs_ret(const regs_t *regs)   { return (long)regs->r.regs[0]; }
void regs_set_ret(regs_t *regs, long v) { regs->r.regs[0] = (unsigned long long)v; }

long regs_arg(const regs_t *regs, int i)
{
    return (long)regs->r.regs[i < 0 || i > 2 ? 2 : i];
}

void regs_set_arg(regs_t *regs, int i, long v)
{
    regs->r.regs[i < 0 || i > 2 ? 2 : i] = (unsigned long long)v;
}

/* arm64는 x8을 바꿔도 커널이 보는 번호가 바뀌지 않아 따로 써야 한다 */
int regs_set_sysno(pid_t pid, regs_t *regs, long sysno)
{
    int no = (int)sysno;
    struct iovec iov = { &no, sizeof(no) };

    if (ptrace(PTRACE_SETREGSET, pid, (void *)NT_ARM_SYSTEM_CALL, &iov) != 0)
        return -1;
    regs->r.regs[8] = (unsigned long long)sysno;
    return 0;
}

#endif
