/*
 * util.c - 공용 도우미 (담당: 주입 엔진)
 */
#include "svac.h"

struct sysname_entry {
    int         sysno;
    const char *name;
};

#define E(x) { SYS_##x, #x }

/* x86_64, arm64 모두 있는 시스템 콜 */
static const struct sysname_entry sysname_table[] = {
    E(read), E(write), E(openat), E(close), E(lseek),
    E(pread64), E(pwrite64), E(readv), E(writev),
    E(fstat), E(newfstatat), E(statx),
    E(mmap), E(mprotect), E(munmap), E(mremap), E(madvise), E(brk),
    E(rt_sigaction), E(rt_sigprocmask), E(rt_sigreturn), E(sigaltstack),
    E(ioctl), E(fcntl), E(flock), E(fsync), E(fdatasync),
    E(truncate), E(ftruncate), E(getdents64), E(getcwd),
    E(chdir), E(fchdir), E(mkdirat), E(unlinkat), E(renameat),
    E(readlinkat), E(faccessat), E(fchmodat), E(fchownat), E(utimensat),
    E(dup), E(dup3), E(pipe2), E(ppoll), E(pselect6),
    E(execve), E(exit), E(exit_group), E(wait4), E(clone),
    E(kill), E(tgkill), E(getpid), E(gettid), E(getppid),
    E(getuid), E(geteuid), E(getgid), E(getegid), E(uname),
    E(nanosleep), E(clock_nanosleep), E(clock_gettime), E(sched_yield),
    E(futex), E(set_tid_address), E(set_robust_list), E(prlimit64),
    E(getrandom), E(sendfile), E(copy_file_range),
#ifdef SYS_rseq
    E(rseq),
#endif
#ifdef SYS_clone3
    E(clone3),
#endif
#ifdef SYS_faccessat2
    E(faccessat2),
#endif
#ifdef SYS_close_range
    E(close_range),
#endif
#ifdef SYS_renameat2
    E(renameat2),
#endif
/* x86_64에만 있는 옛 시스템 콜 (arm64에는 없음) */
#ifdef __x86_64__
    E(open), E(creat), E(stat), E(lstat), E(access), E(poll), E(select),
    E(pipe), E(dup2), E(fork), E(vfork), E(getdents), E(readlink),
    E(unlink), E(mkdir), E(rmdir), E(rename), E(chmod), E(chown),
    E(arch_prctl), E(time),
#endif
};

#undef E

const char *sysname(int sysno)
{
    size_t i;

    for (i = 0; i < sizeof(sysname_table) / sizeof(sysname_table[0]); i++)
        if (sysname_table[i].sysno == sysno)
            return sysname_table[i].name;
    return "?";
}
