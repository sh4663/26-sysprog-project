/*
 * verdict.c - 결과 판정
 *
 * 담당: 이민석
 *
 * 시나리오 실행 결과(run_result)와 출력 파일을 정상 실행(origin)과 비교해
 * OK / Handled / Expected / Crash / Hang / Silent failure 중 하나로 판정한다.
 */
#define _GNU_SOURCE
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <stdio.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "svac.h"

#define VERDICT_BUFSIZE 4096

/* ------------------------------------------------------------------ */
/* 파일 비교                                                           */
/* ------------------------------------------------------------------ */

/* 경로를 dir/name으로 만든다. 성공 0, 너무 길면 -1 */
static int verdict_join(char *out, size_t size, const char *dir, const char *name)
{
    int len = snprintf(out, size, "%s/%s", dir, name);

    return (len < 0 || (size_t)len >= size) ? -1 : 0;
}

/* 최상위 폴더에서 비교하지 않는 로그 파일인가 */
static int verdict_is_log(const char *name)
{
    return strcmp(name, STDOUT_LOG) == 0 ||
           strcmp(name, STDERR_LOG) == 0 ||
           strcmp(name, TRACE_LOG) == 0;
}

/*
 * len바이트를 채울 때까지 읽는다 (EINTR, 짧은 읽기 처리).
 * 반환: 읽은 바이트 수 (EOF면 len보다 작음), 실패 -1
 */
static ssize_t verdict_read_full(int fd, char *buf, size_t len)
{
    size_t got = 0;

    while (got < len) {
        ssize_t r = read(fd, buf + got, len - got);

        if (r < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        if (r == 0)
            break;
        got += (size_t)r;
    }
    return (ssize_t)got;
}

/* 일반 파일 두 개의 내용을 비교한다. 같으면 1, 다르면 0, 오류 -1 */
static int verdict_file_equal(const char *a, const char *b)
{
    char buf_a[VERDICT_BUFSIZE], buf_b[VERDICT_BUFSIZE];
    int fd_a, fd_b, ret = -1;

    fd_a = open(a, O_RDONLY | O_CLOEXEC);
    if (fd_a < 0)
        return -1;
    fd_b = open(b, O_RDONLY | O_CLOEXEC);
    if (fd_b < 0) {
        close(fd_a);
        return -1;
    }

    for (;;) {
        ssize_t n_a = verdict_read_full(fd_a, buf_a, sizeof(buf_a));
        ssize_t n_b = verdict_read_full(fd_b, buf_b, sizeof(buf_b));

        if (n_a < 0 || n_b < 0)
            break;                               /* ret = -1 */
        if (n_a != n_b || memcmp(buf_a, buf_b, (size_t)n_a) != 0) {
            ret = 0;
            break;
        }
        if (n_a == 0) {                          /* 둘 다 EOF */
            ret = 1;
            break;
        }
    }

    close(fd_a);
    close(fd_b);
    return ret;
}

static int verdict_dir_equal(const char *a, const char *b, int top);

/*
 * 경로 두 개(파일, 폴더, 링크)를 비교한다.
 * b가 없으면 다른 것으로 본다. 같으면 1, 다르면 0, 오류 -1
 */
static int verdict_entry_equal(const char *a, const char *b)
{
    struct stat st_a, st_b;

    if (lstat(a, &st_a) != 0)
        return errno == ENOENT ? 0 : -1;
    if (lstat(b, &st_b) != 0)
        return errno == ENOENT ? 0 : -1;

    if ((st_a.st_mode & S_IFMT) != (st_b.st_mode & S_IFMT))
        return 0;

    if (S_ISREG(st_a.st_mode)) {
        if (st_a.st_size != st_b.st_size)
            return 0;
        return verdict_file_equal(a, b);
    }
    if (S_ISDIR(st_a.st_mode))
        return verdict_dir_equal(a, b, 0);
    if (S_ISLNK(st_a.st_mode)) {
        char la[PATH_MAX], lb[PATH_MAX];
        ssize_t n_a = readlink(a, la, sizeof(la));
        ssize_t n_b = readlink(b, lb, sizeof(lb));

        if (n_a < 0 || n_b < 0)
            return -1;
        return n_a == n_b && memcmp(la, lb, (size_t)n_a) == 0;
    }
    return 1;   /* FIFO 등: 종류가 같으면 같은 것으로 본다 */
}

/*
 * from 폴더의 항목마다 to 폴더에 같은 이름이 있는지 본다.
 * check_content가 1이면 내용까지 비교한다 (하위 폴더는 재귀).
 * top이 1이면 로그 파일 3개는 건너뛴다.
 * 같으면 1, 다르면 0, 오류 -1
 */
static int verdict_dir_walk(const char *from, const char *to,
                            int top, int check_content)
{
    char path_from[PATH_MAX], path_to[PATH_MAX];
    struct dirent *ent;
    DIR *dir;
    int ret = 1;

    dir = opendir(from);
    if (dir == NULL)
        return -1;

    while (ret == 1) {
        errno = 0;
        ent = readdir(dir);
        if (ent == NULL) {
            if (errno != 0)
                ret = -1;
            break;
        }
        if (strcmp(ent->d_name, ".") == 0 || strcmp(ent->d_name, "..") == 0)
            continue;
        if (top && verdict_is_log(ent->d_name))
            continue;

        if (verdict_join(path_from, sizeof(path_from), from, ent->d_name) != 0 ||
            verdict_join(path_to, sizeof(path_to), to, ent->d_name) != 0) {
            ret = -1;
            break;
        }

        if (check_content) {
            ret = verdict_entry_equal(path_from, path_to);
        } else {
            struct stat st;

            if (lstat(path_to, &st) != 0)
                ret = errno == ENOENT ? 0 : -1;
        }
    }

    closedir(dir);
    return ret;
}

/* 폴더 두 개를 비교한다. 같으면 1, 다르면 0, 오류 -1 */
static int verdict_dir_equal(const char *a, const char *b, int top)
{
    int ret = verdict_dir_walk(a, b, top, 1);   /* a의 항목: 내용까지 */

    if (ret != 1)
        return ret;
    return verdict_dir_walk(b, a, top, 0);      /* b에만 있는 항목 */
}

/*
 * 두 폴더의 실행 결과가 같은지 비교한다.
 * 비교 대상: stdout.log, 그리고 로그 3개를 뺀 폴더 안의 모든 파일 (하위 폴더 포함).
 * 반환: 같으면 1, 다르면 0, 오류 -1
 */
int outputs_equal(const char *dir_a, const char *dir_b)
{
    char out_a[PATH_MAX], out_b[PATH_MAX];
    struct stat st;
    int ret;

    if (dir_a == NULL || dir_b == NULL)
        return -1;
    if (verdict_join(out_a, sizeof(out_a), dir_a, STDOUT_LOG) != 0 ||
        verdict_join(out_b, sizeof(out_b), dir_b, STDOUT_LOG) != 0)
        return -1;

    /* stdout.log는 엔진이 항상 만들므로, 없으면 비교할 수 없는 상태다 */
    if (lstat(out_a, &st) != 0 || lstat(out_b, &st) != 0)
        return -1;

    ret = verdict_entry_equal(out_a, out_b);
    if (ret != 1)
        return ret;
    return verdict_dir_equal(dir_a, dir_b, 1);
}

/* ------------------------------------------------------------------ */
/* 판정                                                                */
/* ------------------------------------------------------------------ */

/*
 * origin_dir(정상 실행)과 run_dir(시나리오)을 비교해 판정한다.
 * 검사 순서:
 *   1. 제한 시간 초과                   -> Hang (이때 status는 의미 없음)
 *   2. 시그널로 종료: 주입한 시그널이면 -> Expected, 아니면 Crash
 *   3. exit != 0                        -> Handled
 *   4. exit 0: 출력이 같으면            -> OK, 다르면 Silent failure
 *      (비교 중 오류가 나면 놓치지 않도록 Silent failure로 본다)
 */
verdict judge(const scenario *sc, const run_result *r,
              const char *origin_dir, const char *run_dir)
{
    int status;

    if (r == NULL)
        return V_SILENT;
    if (r->timed_out)
        return V_HANG;

    status = r->status;
    if (WIFSIGNALED(status)) {
        if (sc != NULL && sc->type == INJ_SIGNAL &&
            WTERMSIG(status) == sc->value)
            return V_EXPECTED;
        return V_CRASH;
    }
    if (!WIFEXITED(status))
        return V_CRASH;   /* 정상 종료도 시그널 종료도 아님: 엔진이 이런 값을 주지 않음 */
    if (WEXITSTATUS(status) != 0)
        return V_HANDLED;

    return outputs_equal(origin_dir, run_dir) == 1 ? V_OK : V_SILENT;
}

/* 화면 표시용 이름 */
const char *verdict_name(verdict v)
{
    static const char *const names[] = {
        [V_OK]       = "OK",
        [V_HANDLED]  = "Handled",
        [V_EXPECTED] = "Expected",
        [V_CRASH]    = "Crash",
        [V_HANG]     = "Hang",
        [V_SILENT]   = "Silent failure",
    };

    if ((int)v < 0 || (size_t)v >= sizeof(names) / sizeof(names[0]))
        return "?";
    return names[v];
}
