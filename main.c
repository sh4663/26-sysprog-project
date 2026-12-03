/*
 * main.c - 옵션 처리, 전체 흐름
 *
 * 담당: 박성해
 */
#define _GNU_SOURCE
#include <errno.h>
#include <ftw.h>
#include <getopt.h>
#include <limits.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <unistd.h>

#include "svac.h"

#define ORIGIN_PATH  RUN_ROOT "/" ORIGIN_DIR
#define ORIGIN2_PATH RUN_ROOT "/" ORIGIN2_DIR

/* on_done 콜백에서 쓰는 판정 결과 */
static verdict *g_verdicts;

static void main_usage(const char *prog)
{
    fprintf(stderr,
            "사용법: %s [-j N] [-t 초] [--text] 대상프로그램 [인자...]\n"
            "  -j N     동시에 실행할 시나리오 수 (기본 %d)\n"
            "  -t 초    시나리오 하나의 제한 시간 (기본 %d)\n"
            "  --text   curses 화면 대신 텍스트 리포트로 출력\n",
            prog, DEFAULT_JOBS, DEFAULT_TIMEOUT);
}

/* 양의 정수 옵션 값을 읽는다. 성공 0, 실패 -1 */
static int main_parse_pos_int(const char *s, int *out)
{
    char *end;
    long v;

    errno = 0;
    v = strtol(s, &end, 10);
    if (errno != 0 || end == s || *end != '\0' || v < 1 || v > INT_MAX)
        return -1;
    *out = (int)v;
    return 0;
}

/*
 * 대상 argv를 복사하면서, 지금 존재하는 파일을 가리키는 인자를 절대 경로로 바꾼다.
 * (엔진이 workdir로 chdir 하므로 상대 경로가 깨지지 않게)
 *  - argv[0]은 '/'가 들어 있을 때만 바꾼다. 없으면 execvp가 PATH에서 찾는다.
 *  - 존재하지 않는 인자(출력 파일 등)는 그대로 둔다.
 * 반환: NULL로 끝나는 새 배열 (각 문자열도 malloc), 실패 NULL
 */
static char **main_make_argv(int argc, char *const argv[])
{
    char **out = calloc((size_t)argc + 1, sizeof(*out));

    if (out == NULL)
        return NULL;

    for (int i = 0; i < argc; i++) {
        const char *a = argv[i];
        int convert = a[0] != '/' && access(a, F_OK) == 0 &&
                      (i > 0 || strchr(a, '/') != NULL);

        out[i] = convert ? realpath(a, NULL) : strdup(a);
        if (out[i] == NULL) {
            perror(a);
            for (int j = 0; j < i; j++)
                free(out[j]);
            free(out);
            return NULL;
        }
    }
    return out;
}

static void main_free_argv(char **argv)
{
    if (argv == NULL)
        return;
    for (int i = 0; argv[i] != NULL; i++)
        free(argv[i]);
    free(argv);
}

static int main_rm_entry(const char *path, const struct stat *st,
                         int flag, struct FTW *ftw)
{
    (void)st; (void)flag; (void)ftw;
    if (remove(path) != 0) {
        perror(path);
        return -1;
    }
    return 0;
}

/* 이전 실행 결과(RUN_ROOT)를 지우고 RUN_ROOT, origin, origin2 폴더를 새로 만든다. */
static int main_prepare_dirs(void)
{
    struct stat st;

    if (lstat(RUN_ROOT, &st) == 0 &&
        nftw(RUN_ROOT, main_rm_entry, 16, FTW_DEPTH | FTW_PHYS) != 0)
        return -1;

    if (mkdir(RUN_ROOT, 0755) != 0) {
        perror(RUN_ROOT);
        return -1;
    }
    if (mkdir(ORIGIN_PATH, 0755) != 0) {
        perror(ORIGIN_PATH);
        return -1;
    }
    if (mkdir(ORIGIN2_PATH, 0755) != 0) {
        perror(ORIGIN2_PATH);
        return -1;
    }
    return 0;
}

/* 파일이 없거나 비어 있으면 1 */
static int main_file_empty(const char *path)
{
    struct stat st;

    return stat(path, &st) != 0 || st.st_size == 0;
}

/* 정상 실행이 제한 시간을 넘기면 svac를 끝낸다.
 * (엔진의 PTRACE_O_EXITKILL로 대상도 함께 죽는다) */
static void main_on_alarm(int sig)
{
    static const char msg[] = "svac: 정상 실행이 제한 시간을 넘었습니다\n";

    (void)sig;
    write(STDERR_FILENO, msg, sizeof(msg) - 1);
    _exit(SVAC_EXIT_ERROR);
}

/* 주입 없이 정상 실행 1번. 성공 0, 실패 -1 */
static int main_run_origin(const char *dir, char *const argv[],
                           int timeout_sec, run_result *r)
{
    int rc;

    memset(r, 0, sizeof(*r));
    alarm((unsigned)timeout_sec);
    rc = engine_run(dir, argv, NULL, r);
    alarm(0);

    if (rc != 0) {
        fprintf(stderr, "svac: 정상 실행 실패 (%s)\n", dir);
        return -1;
    }
    return 0;
}

/* run_all이 시나리오 하나가 끝날 때마다 부른다: 판정하고 화면에 반영 */
static void main_on_done(int idx, const scenario *sc, const run_result *r)
{
    char run_dir[PATH_LEN];

    snprintf(run_dir, sizeof(run_dir), "%s/%04d", RUN_ROOT, idx + 1);
    g_verdicts[idx] = judge(sc, r, ORIGIN_PATH, run_dir);
    ui_update(idx, sc, g_verdicts[idx]);
}

int main(int argc, char *argv[])
{
    static const struct option long_opts[] = {
        { "text", no_argument, NULL, 'T' },
        { NULL, 0, NULL, 0 }
    };
    int max_jobs = DEFAULT_JOBS;
    int timeout_sec = DEFAULT_TIMEOUT;
    int use_curses = 1;
    int opt, n, rc, exit_code = SVAC_EXIT_ERROR;
    char **target = NULL;
    scenario *list = NULL;
    run_result *results = NULL;
    run_result r1, r2;

    /* 1. 옵션: '+'로 대상 프로그램 이름이 나오면 파싱을 멈춘다 */
    while ((opt = getopt_long(argc, argv, "+j:t:", long_opts, NULL)) != -1) {
        switch (opt) {
        case 'j':
            if (main_parse_pos_int(optarg, &max_jobs) != 0) {
                fprintf(stderr, "svac: -j 값이 잘못됨: %s\n", optarg);
                main_usage(argv[0]);
                return SVAC_EXIT_ERROR;
            }
            break;
        case 't':
            if (main_parse_pos_int(optarg, &timeout_sec) != 0) {
                fprintf(stderr, "svac: -t 값이 잘못됨: %s\n", optarg);
                main_usage(argv[0]);
                return SVAC_EXIT_ERROR;
            }
            break;
        case 'T':
            use_curses = 0;
            break;
        default:
            main_usage(argv[0]);
            return SVAC_EXIT_ERROR;
        }
    }
    if (optind >= argc) {
        main_usage(argv[0]);
        return SVAC_EXIT_ERROR;
    }

    /* 2. 대상 argv: 이미 있는 파일 인자는 절대 경로로 */
    target = main_make_argv(argc - optind, argv + optind);
    if (target == NULL)
        return SVAC_EXIT_ERROR;

    /* 3. 폴더 준비 (이전 결과는 지움) */
    signal(SIGALRM, main_on_alarm);
    if (main_prepare_dirs() != 0)
        goto out;

    /* 4. 정상 실행 2번 + 결정성 검사 */
    if (main_run_origin(ORIGIN_PATH, target, timeout_sec, &r1) != 0 ||
        main_run_origin(ORIGIN2_PATH, target, timeout_sec, &r2) != 0)
        goto out;

    /* exec 실패: 엔진은 대상이 exit 127로 끝난 것처럼 돌려주고,
     * execve가 끝나지 않았으므로 trace.log는 비어 있다 */
    if (WIFEXITED(r1.status) && WEXITSTATUS(r1.status) == 127 &&
        main_file_empty(ORIGIN_PATH "/" TRACE_LOG)) {
        fprintf(stderr, "svac: 대상 프로그램을 실행할 수 없습니다: %s "
                        "(자세한 내용: %s/%s)\n",
                target[0], ORIGIN_PATH, STDERR_LOG);
        goto out;
    }

    if (!WIFEXITED(r1.status) || WEXITSTATUS(r1.status) != 0)
        fprintf(stderr, "svac: 경고: 정상 실행이 exit 0으로 끝나지 않았습니다\n");
    rc = outputs_equal(ORIGIN_PATH, ORIGIN2_PATH);
    if (rc != 1 || r1.status != r2.status)
        fprintf(stderr, "svac: 경고: 정상 실행 2번의 결과가 다릅니다. "
                        "대상이 결정적이지 않으면 판정이 틀릴 수 있습니다\n");

    /* 5. 시나리오 생성 */
    n = plan_scenarios(ORIGIN_PATH "/" TRACE_LOG, &list);
    if (n < 0)
        goto out;
    if (n == 0) {
        fprintf(stderr, "svac: 주입할 시스템 콜이 없습니다\n");
        exit_code = SVAC_EXIT_CLEAN;
        goto out;
    }

    results = calloc((size_t)n, sizeof(*results));
    g_verdicts = calloc((size_t)n, sizeof(*g_verdicts));
    if (results == NULL || g_verdicts == NULL) {
        perror("calloc");
        goto out;
    }

    /* 6. 실행 · 판정 · 화면 */
    ui_init(use_curses);
    rc = run_all(target, list, n, max_jobs, timeout_sec, results, main_on_done);
    ui_finish();

    if (rc != 0) {
        fprintf(stderr, "svac: 일부 시나리오를 실행하지 못했습니다\n");
        goto out;
    }

    /* 7. 종료 코드 */
    exit_code = SVAC_EXIT_CLEAN;
    for (int i = 0; i < n; i++) {
        if (g_verdicts[i] == V_SILENT || g_verdicts[i] == V_CRASH ||
            g_verdicts[i] == V_HANG) {
            exit_code = SVAC_EXIT_BUGS;
            break;
        }
    }

out:
    free(g_verdicts);
    free(results);
    free(list);
    main_free_argv(target);
    return exit_code;
}
