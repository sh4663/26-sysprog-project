/*
 * engine.c - ptrace 주입 엔진 (담당: 주입 엔진)
 *
 * 대상 프로그램을 PTRACE_SYSCALL로 실행하면서 시스템 콜마다 두 번 멈춘다.
 *   진입 멈춤: 번호·인자를 기록하고, 주입할 호출이면
 *              INJ_ERRNO  -> 번호를 -1로 바꿔 커널이 실행하지 않게 함
 *              INJ_SHORT  -> 세 번째 인자(count)를 value로 줄임
 *              INJ_SIGNAL -> 대상에 시그널 value를 보냄
 *   종료 멈춤: INJ_ERRNO면 반환값을 -value로 덮어쓰고, trace.log에 한 줄 쓴다.
 */
#include <errno.h>
#include <fcntl.h>
#include <signal.h>
#include <stdio.h>
#include <string.h>
#include <sys/ptrace.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "svac.h"
#include "regs.h"

#define ENGINE_MAX_SYSNO 1024   /* x86_64, arm64 모두 번호가 이보다 작다 */

/* 진입 멈춤에서 모아 두었다가 종료 멈춤에서 쓰는 호출 정보 */
typedef struct {
    long sysno;
    int  nth;
    long arg[3];
    int  inj;          /* 이 호출에 주입했으면 1 */
    int  inj_errno;    /* 종료 멈춤에서 반환값을 덮어써야 하면 1 */
} engine_call;

/* waitpid를 EINTR이면 다시 부른다 */
static pid_t engine_wait(pid_t pid, int *status)
{
    pid_t r;

    do {
        r = waitpid(pid, status, 0);
    } while (r < 0 && errno == EINTR);
    return r;
}

/* fd를 path로 연 파일로 바꾼다. 성공 0, 실패 -1 */
static int engine_redirect(int fd, const char *path, int flags)
{
    int nfd = open(path, flags, 0644);

    if (nfd < 0)
        return -1;
    if (nfd != fd) {
        if (dup2(nfd, fd) < 0)
            return -1;
        close(nfd);
    }
    return 0;
}

/* 자식: 추적 준비 후 대상을 exec. 돌아오지 않는다 */
static _Noreturn void engine_child(const char *workdir, char *const argv[])
{
    if (ptrace(PTRACE_TRACEME, 0, NULL, NULL) != 0)
        _exit(127);
    if (chdir(workdir) != 0)
        _exit(127);
    if (engine_redirect(STDIN_FILENO, "/dev/null", O_RDONLY) != 0 ||
        engine_redirect(STDOUT_FILENO, STDOUT_LOG, O_WRONLY | O_CREAT | O_TRUNC) != 0 ||
        engine_redirect(STDERR_FILENO, STDERR_LOG, O_WRONLY | O_CREAT | O_TRUNC) != 0)
        _exit(127);

    execvp(argv[0], argv);
    /* stderr는 이미 stderr.log로 바뀌어 있다 */
    dprintf(STDERR_FILENO, "svac: exec %s: %s\n", argv[0], strerror(errno));
    _exit(127);
}

/* 진입 멈춤 처리. 성공 0, 실패 -1 */
static int engine_on_enter(pid_t pid, const scenario *sc, int *counts,
                           engine_call *call, run_result *out)
{
    regs_t regs;
    int i, dirty = 0;

    if (regs_read(pid, &regs) != 0)
        return -1;

    memset(call, 0, sizeof(*call));
    call->sysno = regs_sysno(&regs);
    for (i = 0; i < 3; i++)
        call->arg[i] = regs_arg(&regs, i);
    if (call->sysno >= 0 && call->sysno < ENGINE_MAX_SYSNO)
        call->nth = ++counts[call->sysno];

    if (sc == NULL || call->sysno != sc->sysno || call->nth != sc->nth)
        return 0;

    call->inj = 1;
    out->injected = 1;

    switch (sc->type) {
    case INJ_ERRNO:
        if (regs_set_sysno(pid, &regs, -1) != 0)
            return -1;
        call->inj_errno = 1;
        dirty = 1;
        break;
    case INJ_SHORT:
        /* 원래 count보다 작을 때만 줄인다 */
        if (sc->value >= 0 && call->arg[2] > sc->value) {
            regs_set_arg(&regs, 2, sc->value);
            call->arg[2] = sc->value;
            dirty = 1;
        }
        break;
    case INJ_SIGNAL:
        /* 시스템 콜이 끝나고 사용자 모드로 돌아갈 때 전달된다 */
        if (kill(pid, sc->value) != 0)
            return -1;
        break;
    }

    if (dirty && regs_write(pid, &regs) != 0)
        return -1;
    return 0;
}

/* trace.log 한 줄: "seq sysno nth arg0 arg1 arg2 ret inj" */
static void engine_log(FILE *trace, long seq, const engine_call *call, long ret)
{
    fprintf(trace, "%ld %ld %d %ld %ld %ld %ld %d\n",
            seq, call->sysno, call->nth,
            call->arg[0], call->arg[1], call->arg[2], ret, call->inj);
}

/* 종료 멈춤 처리: 필요하면 반환값을 덮어쓰고 trace.log에 한 줄 쓴다 */
static int engine_on_exit(pid_t pid, const scenario *sc, long *seq,
                          const engine_call *call, FILE *trace)
{
    regs_t regs;
    long ret;

    if (regs_read(pid, &regs) != 0)
        return -1;

    if (call->inj_errno) {
        regs_set_ret(&regs, -(long)sc->value);
        if (regs_write(pid, &regs) != 0)
            return -1;
    }
    ret = regs_ret(&regs);

    engine_log(trace, ++*seq, call, ret);
    return 0;
}

int engine_run(const char *workdir, char *const argv[],
               const scenario *sc, run_result *out)
{
    char path[PATH_LEN];
    int counts[ENGINE_MAX_SYSNO];
    engine_call call;
    FILE *trace;
    long seq = 0;
    int in_syscall = 0;
    int status, sig;
    pid_t pid;

    memset(out, 0, sizeof(*out));
    memset(counts, 0, sizeof(counts));
    memset(&call, 0, sizeof(call));

    snprintf(path, sizeof(path), "%s/%s", workdir, TRACE_LOG);
    /* "e" = O_CLOEXEC: 대상이 trace.log fd를 물려받지 않게 (fd 번호가 3부터 시작) */
    trace = fopen(path, "we");
    if (trace == NULL) {
        perror(path);
        return -1;
    }
    /* tracer가 SIGKILL 당해도(Hang) 거기까지의 기록은 남도록 줄 단위로 쓴다 */
    setvbuf(trace, NULL, _IOLBF, 0);

    fflush(NULL);
    pid = fork();
    if (pid < 0) {
        perror("fork");
        fclose(trace);
        return -1;
    }
    if (pid == 0)
        engine_child(workdir, argv);

    /* 첫 멈춤: execve가 끝난 직후의 SIGTRAP. 여기서부터 센다 */
    if (engine_wait(pid, &status) < 0 || !WIFSTOPPED(status)) {
        fprintf(stderr, "svac: 대상 실행 실패 (%s/%s 참고)\n", workdir, STDERR_LOG);
        fclose(trace);
        return -1;
    }
    if (ptrace(PTRACE_SETOPTIONS, pid, NULL,
               (void *)(long)(PTRACE_O_EXITKILL | PTRACE_O_TRACESYSGOOD |
                              PTRACE_O_TRACEEXEC)) != 0) {
        perror("ptrace(SETOPTIONS)");
        kill(pid, SIGKILL);
        engine_wait(pid, &status);
        fclose(trace);
        return -1;
    }

    sig = 0;
    for (;;) {
        if (ptrace(PTRACE_SYSCALL, pid, NULL, (void *)(long)sig) != 0 && errno != ESRCH)
            goto fail;
        sig = 0;

        if (engine_wait(pid, &status) < 0)
            goto fail;
        if (WIFEXITED(status) || WIFSIGNALED(status)) {
            /* exit_group처럼 돌아오지 않은 호출도 기록한다 (ret는 0) */
            if (in_syscall)
                engine_log(trace, ++seq, &call, 0);
            break;
        }
        if (!WIFSTOPPED(status))
            continue;

        if (WSTOPSIG(status) == (SIGTRAP | 0x80)) {
            /* 시스템 콜 멈춤: 진입과 종료가 번갈아 온다 */
            int rc = in_syscall ? engine_on_exit(pid, sc, &seq, &call, trace)
                                : engine_on_enter(pid, sc, counts, &call, out);
            if (rc != 0 && errno != ESRCH)
                goto fail;
            in_syscall = !in_syscall;
        } else if (WSTOPSIG(status) == SIGTRAP && (status >> 16) != 0) {
            /* PTRACE_EVENT_EXEC 등 이벤트 멈춤: 시그널 아님 */
        } else {
            /* 일반 시그널: 대상에 그대로 전달 (주입한 SIGINT/SIGPIPE 포함) */
            sig = WSTOPSIG(status);
        }
    }

    out->status = status;
    fclose(trace);
    return 0;

fail:
    perror("svac: ptrace");
    kill(pid, SIGKILL);
    engine_wait(pid, &status);
    fclose(trace);
    return -1;
}
