/*
 * check.c - 테스트 대상으로 svac를 돌려 종료 코드가 기대와 같은지 확인한다
 *
 * 담당: 이민석
 *
 * 사용법: (레포 최상위에서) make check
 *
 * svac는 현재 폴더에 svac-runs/를 만들고, 출력 파일이 현재 폴더에 없어야 하므로
 * 대상마다 빈 임시 폴더를 만들어 그 안에서 실행한다.
 * 종료 코드: 0 = 모두 통과, 1 = FAIL 있음, 2 = 준비 실패
 */
#define _GNU_SOURCE
#include <errno.h>
#include <fcntl.h>
#include <ftw.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#define TAIL_LINES     5
#define NFTW_MAX_FDS   16
#define FILE_BUF_SIZE  8192
#define NONDET_WARNING "결과가 다릅니다"

static char g_root[PATH_MAX];
static char g_svac[PATH_MAX];
static char g_tmp[] = "/tmp/svac-check-XXXXXX";

/* 경로 = g_root/rel */
static void root_path(char *out, size_t len, const char *rel)
{
    snprintf(out, len, "%s/%s", g_root, rel);
}

/*
 * dir 안에서 "svac --text args..." 를 실행한다.
 * stdout은 report.txt, stderr는 stderr.txt 로 보낸다.
 * 반환: svac 종료 코드, 실행 실패 -1
 */
static int run_svac(const char *dir, char *const args[])
{
    pid_t pid = fork();
    int status;

    if (pid < 0) {
        perror("fork");
        return -1;
    }
    if (pid == 0) {
        int out, err;

        if (chdir(dir) < 0)
            _exit(127);
        out = open("report.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        err = open("stderr.txt", O_WRONLY | O_CREAT | O_TRUNC, 0644);
        if (out < 0 || err < 0 || dup2(out, STDOUT_FILENO) < 0 ||
            dup2(err, STDERR_FILENO) < 0)
            _exit(127);
        close(out);
        close(err);
        execv(g_svac, args);
        _exit(127);
    }
    if (waitpid(pid, &status, 0) < 0) {
        perror("waitpid");
        return -1;
    }
    return WIFEXITED(status) ? WEXITSTATUS(status) : -1;
}

/* 파일 내용을 buf에 읽는다 (최대 len-1 바이트, NUL로 끝남). 실패 -1 */
static int read_file(const char *path, char *buf, size_t len)
{
    int fd = open(path, O_RDONLY);
    size_t total = 0;
    ssize_t n;

    if (fd < 0)
        return -1;
    while (total < len - 1 &&
           (n = read(fd, buf + total, len - 1 - total)) != 0) {
        if (n < 0) {
            if (errno == EINTR)
                continue;
            close(fd);
            return -1;
        }
        total += (size_t)n;
    }
    buf[total] = '\0';
    close(fd);
    return 0;
}

/* 파일의 마지막 TAIL_LINES 줄을 들여쓰기해서 출력한다 */
static void print_tail(const char *path)
{
    char buf[FILE_BUF_SIZE];
    const char *p;
    int lines = 0;

    if (read_file(path, buf, sizeof(buf)) < 0)
        return;
    p = buf + strlen(buf);
    if (p > buf && p[-1] == '\n')
        p--;
    while (p > buf && lines < TAIL_LINES) {
        p--;
        if (*p == '\n')
            lines++;
    }
    if (*p == '\n')
        p++;
    for (; *p; p++) {
        if (p == buf || p[-1] == '\n')
            fputs("      ", stdout);
        putchar(*p);
    }
    if (buf[0] && buf[strlen(buf) - 1] != '\n')
        putchar('\n');
}

/* g_tmp/name 폴더를 만들어 out에 경로를 넣는다. 실패 -1 */
static int make_case_dir(const char *name, char *out, size_t len)
{
    snprintf(out, len, "%s/%s", g_tmp, name);
    if (mkdir(out, 0755) < 0) {
        perror(out);
        return -1;
    }
    return 0;
}

/* 종료 코드 검사 하나. 통과 0, 실패 1 */
static int check_exit(const char *name, int want, char *const args[])
{
    char dir[PATH_MAX], err_path[PATH_MAX];
    int got;

    if (make_case_dir(name, dir, sizeof(dir)) < 0)
        return 1;
    got = run_svac(dir, args);
    if (got == want) {
        printf("PASS  %s (exit %d)\n", name, got);
        return 0;
    }
    printf("FAIL  %s: exit %d, 기대 %d\n", name, got, want);
    snprintf(err_path, sizeof(err_path), "%s/stderr.txt", dir);
    print_tail(err_path);
    return 1;
}

/* nondet: 종료 코드와 상관없이 결정성 경고가 나와야 한다. 통과 0, 실패 1 */
static int check_nondet(char *const args[])
{
    char dir[PATH_MAX], err_path[PATH_MAX], buf[FILE_BUF_SIZE];

    if (make_case_dir("nondet", dir, sizeof(dir)) < 0)
        return 1;
    run_svac(dir, args);
    snprintf(err_path, sizeof(err_path), "%s/stderr.txt", dir);
    if (read_file(err_path, buf, sizeof(buf)) == 0 &&
        strstr(buf, NONDET_WARNING) != NULL) {
        printf("PASS  nondet (결정성 경고)\n");
        return 0;
    }
    printf("FAIL  nondet: 결정성 경고가 나오지 않음\n");
    return 1;
}

static int remove_entry(const char *path, const struct stat *sb, int flag,
                        struct FTW *ftw)
{
    (void)sb;
    (void)flag;
    (void)ftw;
    if (remove(path) < 0)
        perror(path);
    return 0;
}

int main(void)
{
    char bug[PATH_MAX], fixed[PATH_MAX], crash[PATH_MAX], nondet[PATH_MAX];
    char input[PATH_MAX];
    int fail = 0;

    if (getcwd(g_root, sizeof(g_root)) == NULL) {
        perror("getcwd");
        return 2;
    }
    root_path(g_svac, sizeof(g_svac), "svac");
    if (access(g_svac, X_OK) < 0) {
        fprintf(stderr, "svac가 없습니다. 레포 최상위에서 make check 하세요.\n");
        return 2;
    }
    if (mkdtemp(g_tmp) == NULL) {
        perror("mkdtemp");
        return 2;
    }

    root_path(bug, sizeof(bug), "targets/mycp_bug");
    root_path(fixed, sizeof(fixed), "targets/mycp_fixed");
    root_path(crash, sizeof(crash), "targets/mycat_crash");
    root_path(nondet, sizeof(nondet), "targets/nondet");
    root_path(input, sizeof(input), "targets/sample.txt");

    /* svac 종료 코드: 0 = 버그 없음, 1 = Silent/Crash/Hang 발견, 2 = 오류 */
    fail |= check_exit("mycp_bug", 1,
                       (char *[]){"svac", "--text", bug, input, "out.txt", NULL});
    fail |= check_exit("mycp_fixed", 0,
                       (char *[]){"svac", "--text", fixed, input, "out.txt", NULL});
    fail |= check_exit("mycat_crash", 1,
                       (char *[]){"svac", "--text", crash, input, NULL});
    fail |= check_nondet((char *[]){"svac", "--text", nondet, NULL});

    nftw(g_tmp, remove_entry, NFTW_MAX_FDS, FTW_DEPTH | FTW_PHYS);
    return fail;
}
