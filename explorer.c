/*
 * explorer.c - 시나리오 생성 · 동시 실행 · 타임아웃
 *
 * 담당: 박성해
 */
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <time.h>
#include <unistd.h>

#include "svac.h"

#define TRACE_LINE_LEN 512

/* 목록 끝에 시나리오 하나를 붙인다. MAX_SCENARIOS에 도달했으면 버린다. */
static void explorer_add(scenario *list, int *n,
                         int sysno, int nth, inj_type type, int value)
{
    if (*n >= MAX_SCENARIOS)
        return;

    list[*n].sysno = sysno;
    list[*n].nth   = nth;
    list[*n].type  = type;
    list[*n].value = value;
    (*n)++;
}

/*
 * 시스템 콜 호출 1개(sysno의 nth번째 호출)에 대한 시나리오를 만든다.
 * 순서는 svac.h의 "시나리오 생성 규칙"을 따른다.
 * 시그널 시나리오는 그 호출의 다른 시나리오 바로 뒤에 붙인다.
 */
static void explorer_add_for_call(scenario *list, int *n, int sysno, int nth)
{
    switch (sysno) {
    case SYS_openat:
        explorer_add(list, n, sysno, nth, INJ_ERRNO, ENOENT);
        break;

    case SYS_read:
        explorer_add(list, n, sysno, nth, INJ_ERRNO, EIO);
        explorer_add(list, n, sysno, nth, INJ_ERRNO, EINTR);
        explorer_add(list, n, sysno, nth, INJ_SHORT, 1);
        if (nth == 1)
            explorer_add(list, n, sysno, nth, INJ_SIGNAL, SIGINT);
        break;

    case SYS_write:
        explorer_add(list, n, sysno, nth, INJ_ERRNO, ENOSPC);
        explorer_add(list, n, sysno, nth, INJ_ERRNO, EIO);
        explorer_add(list, n, sysno, nth, INJ_SHORT, 1);
        if (nth == 1)
            explorer_add(list, n, sysno, nth, INJ_SIGNAL, SIGPIPE);
        break;

    case SYS_close:
        explorer_add(list, n, sysno, nth, INJ_ERRNO, EIO);
        break;

    default:
        break;   /* 그 밖의 시스템 콜은 주입하지 않음 */
    }
}

/*
 * 정상 실행의 trace.log를 읽어 시나리오 목록을 만든다.
 * trace.log 한 줄: "seq sysno nth arg0 arg1 arg2 ret inj"
 * *out_list는 malloc으로 할당하며, free는 부른 쪽(main.c)이 한다.
 * 반환: 시나리오 개수, 실패 -1
 */
int plan_scenarios(const char *trace_path, scenario **out_list)
{
    FILE *fp;
    scenario *list;
    char line[TRACE_LINE_LEN];
    int n = 0;

    if (trace_path == NULL || out_list == NULL)
        return -1;

    fp = fopen(trace_path, "r");
    if (fp == NULL) {
        perror(trace_path);
        return -1;
    }

    list = malloc(MAX_SCENARIOS * sizeof(*list));
    if (list == NULL) {
        perror("malloc");
        fclose(fp);
        return -1;
    }

    while (n < MAX_SCENARIOS && fgets(line, sizeof(line), fp) != NULL) {
        int sysno, nth, inj;

        if (line[0] == '\n' || line[0] == '\0')
            continue;   /* 빈 줄은 건너뜀 */

        /* seq, arg0~2, ret는 쓰지 않으므로 단어 단위로 읽고 버린다 (%*s).
         * (%*ld는 gcc가 -Wformat 경고를 냄) */
        if (sscanf(line, "%*s %d %d %*s %*s %*s %*s %d",
                   &sysno, &nth, &inj) != 3 || nth < 1) {
            fprintf(stderr, "%s: 잘못된 줄: %s", trace_path, line);
            free(list);
            fclose(fp);
            return -1;
        }

        explorer_add_for_call(list, &n, sysno, nth);
    }

    if (ferror(fp)) {
        perror(trace_path);
        free(list);
        fclose(fp);
        return -1;
    }

    fclose(fp);
    *out_list = list;
    return n;
}

/* ------------------------------------------------------------------ */
/* run_all                                                             */
/* ------------------------------------------------------------------ */

/* 실행 중인 시나리오 1개 (tracer 프로세스 1개) */
typedef struct {
    pid_t      pid;       /* tracer pid */
    int        fd;        /* 결과를 받는 pipe 읽기 쪽 */
    int        idx;       /* 시나리오 번호 (0부터) */
    double     start;     /* 시작 시각 (초, CLOCK_MONOTONIC) */
    size_t     got;       /* 지금까지 받은 바이트 수 */
    run_result buf;       /* 받는 중인 결과 */
} explorer_job;

static double explorer_now(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_MONOTONIC, &ts);
    return ts.tv_sec + ts.tv_nsec / 1e9;
}

/* buf 전체를 쓴다. EINTR이나 일부만 쓰인 경우도 처리. 성공 0, 실패 -1 */
static int explorer_write_all(int fd, const void *buf, size_t len)
{
    const char *p = buf;

    while (len > 0) {
        ssize_t w = write(fd, p, len);
        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        p += w;
        len -= (size_t)w;
    }
    return 0;
}

/*
 * tracer 프로세스 본체. 자식에서만 실행되고 돌아오지 않는다.
 * engine_run 결과를 pipe로 보낸다. engine_run이 실패하면 아무것도 보내지 않는다.
 */
static _Noreturn void explorer_tracer(int wfd, const char *workdir,
                            char *const argv[], const scenario *sc)
{
    run_result r;

    memset(&r, 0, sizeof(r));
    if (engine_run(workdir, argv, sc, &r) != 0)
        _exit(1);
    if (explorer_write_all(wfd, &r, sizeof(r)) != 0)
        _exit(1);
    _exit(0);
}

/* 시나리오 idx를 실행할 tracer를 띄운다. 성공 0, 실패 -1 */
static int explorer_start(explorer_job *job, int idx,
                          char *const argv[], const scenario *sc)
{
    char workdir[PATH_LEN];
    int fds[2];
    pid_t pid;

    snprintf(workdir, sizeof(workdir), "%s/%04d", RUN_ROOT, idx + 1);
    if (mkdir(workdir, 0755) != 0 && errno != EEXIST) {
        perror(workdir);
        return -1;
    }

    if (pipe(fds) != 0) {
        perror("pipe");
        return -1;
    }
    /* 대상 프로그램이 exec할 때 pipe가 따라가지 않도록 한다.
     * (대상이 쓰기 쪽을 들고 있으면 tracer가 죽어도 EOF가 오지 않는다) */
    fcntl(fds[0], F_SETFD, FD_CLOEXEC);
    fcntl(fds[1], F_SETFD, FD_CLOEXEC);

    fflush(NULL);   /* stdio 버퍼가 자식에 복사돼 두 번 출력되지 않게 */
    pid = fork();
    if (pid < 0) {
        perror("fork");
        close(fds[0]);
        close(fds[1]);
        return -1;
    }
    if (pid == 0) {
        close(fds[0]);
        explorer_tracer(fds[1], workdir, argv, sc);
    }

    close(fds[1]);
    memset(job, 0, sizeof(*job));
    job->pid   = pid;
    job->fd    = fds[0];
    job->idx   = idx;
    job->start = explorer_now();
    return 0;
}

/* 끝난(또는 죽인) tracer를 거둬서 결과를 채운다. 결과를 다 받았으면 0, 아니면 -1 */
static int explorer_finish(explorer_job *job, run_result *out, int timed_out)
{
    int ok = 0;

    close(job->fd);
    while (waitpid(job->pid, NULL, 0) < 0 && errno == EINTR)
        ;

    memset(out, 0, sizeof(*out));
    if (timed_out) {
        /* tracer를 죽였으므로 대상의 종료 상태는 알 수 없다 */
        out->timed_out = 1;
    } else if (job->got == sizeof(run_result)) {
        *out = job->buf;
    } else {
        fprintf(stderr, "svac: 시나리오 %04d 실행 실패\n", job->idx + 1);
        ok = -1;
    }
    return ok;
}

/*
 * 시나리오 n개를 최대 max_jobs개씩 동시에 실행한다.
 * RUN_ROOT 폴더는 부른 쪽(main.c)이 미리 만들어 둔다.
 * engine_run이 실패한 시나리오가 있어도 나머지는 끝까지 실행하고,
 * 마지막에 -1을 반환한다. (그 시나리오의 results는 0으로 채움)
 */
int run_all(char *const argv[], scenario *list, int n,
            int max_jobs, int timeout_sec, run_result *results,
            run_done_fn on_done)
{
    explorer_job *jobs;
    struct pollfd *pfds;
    int active = 0;     /* jobs[0 .. active-1]이 실행 중 */
    int next = 0;       /* 다음에 띄울 시나리오 번호 */
    int ret = 0;

    if (argv == NULL || argv[0] == NULL || n < 0 ||
        (n > 0 && (list == NULL || results == NULL)) ||
        max_jobs < 1 || timeout_sec < 1)
        return -1;

    jobs = malloc(max_jobs * sizeof(*jobs));
    pfds = malloc(max_jobs * sizeof(*pfds));
    if (jobs == NULL || pfds == NULL) {
        perror("malloc");
        free(jobs);
        free(pfds);
        return -1;
    }

    while (next < n || active > 0) {
        double now;
        int wait_ms, i;

        /* 1. 빈 자리만큼 새 시나리오를 띄운다 */
        while (active < max_jobs && next < n) {
            if (explorer_start(&jobs[active], next, argv, &list[next]) != 0)
                goto fatal;
            active++;
            next++;
        }

        /* 2. 가장 먼저 시간이 끝나는 작업까지만 기다린다 */
        now = explorer_now();
        wait_ms = timeout_sec * 1000;
        for (i = 0; i < active; i++) {
            double left = jobs[i].start + timeout_sec - now;
            int ms = left <= 0 ? 0 : (int)(left * 1000) + 1;
            if (ms < wait_ms)
                wait_ms = ms;
            pfds[i].fd = jobs[i].fd;
            pfds[i].events = POLLIN;
            pfds[i].revents = 0;
        }

        if (poll(pfds, active, wait_ms) < 0) {
            if (errno == EINTR)
                continue;
            perror("poll");
            goto fatal;
        }

        /* 3. 결과를 읽고, 끝났거나 시간이 다 된 작업을 정리한다.
         *    뒤에서부터 돌면서 끝난 자리는 마지막 작업으로 채운다. */
        now = explorer_now();
        for (i = active - 1; i >= 0; i--) {
            explorer_job *job = &jobs[i];
            int done = 0, timed_out = 0;

            if (pfds[i].revents & (POLLIN | POLLHUP | POLLERR)) {
                ssize_t r = read(job->fd, (char *)&job->buf + job->got,
                                 sizeof(run_result) - job->got);
                if (r > 0)
                    job->got += (size_t)r;
                else if (r == 0 || errno != EINTR)
                    done = 1;   /* EOF: tracer가 끝남 */
            }

            if (!done && now - job->start >= timeout_sec) {
                kill(job->pid, SIGKILL);
                done = 1;
                timed_out = 1;
            }

            if (!done)
                continue;

            if (explorer_finish(job, &results[job->idx], timed_out) != 0)
                ret = -1;
            if (on_done != NULL)
                on_done(job->idx, &list[job->idx], &results[job->idx]);

            jobs[i] = jobs[active - 1];
            pfds[i] = pfds[active - 1];
            active--;
        }
    }

    free(jobs);
    free(pfds);
    return ret;

fatal:
    /* 더 진행할 수 없음: 실행 중인 tracer를 모두 정리한다 */
    for (int i = 0; i < active; i++) {
        kill(jobs[i].pid, SIGKILL);
        close(jobs[i].fd);
        while (waitpid(jobs[i].pid, NULL, 0) < 0 && errno == EINTR)
            ;
    }
    free(jobs);
    free(pfds);
    return -1;
}
