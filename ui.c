/*
 * ui.c - curses 화면 · 텍스트 리포트
 *
 * 담당: 이민석
 *
 * 두 가지 모드가 있다.
 *   텍스트 모드 (--text, 또는 터미널이 아닐 때)
 *     - 시나리오가 끝날 때마다 진행 상황을 stderr에 한 줄씩 쓴다
 *     - 끝나면 전체 결과 표와 버그 의심 목록을 stdout에 쓴다
 *   curses 모드
 *     - 실행 중: 진행 막대, 판정별 개수, 최근에 끝난 시나리오
 *     - 끝난 뒤: 시나리오 목록을 둘러보고, Enter로 상세 화면
 *       (시스템 콜 흐름, 정상 실행과의 출력 차이, stderr)을 연다
 *
 * Makefile이 -lncurses(와이드 문자 미지원)로 링크하므로 curses 화면의
 * 문구는 ASCII로만 쓴다. 텍스트 리포트는 한글로 쓴다.
 */
#define _GNU_SOURCE
#include <curses.h>
#include <dirent.h>
#include <errno.h>
#include <signal.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "svac.h"

#define UI_ORIGIN        RUN_ROOT "/" ORIGIN_DIR
#define UI_LINE_LEN      512        /* 상세 화면 한 줄 최대 길이 */
#define UI_FLOW_CONTEXT  8          /* 주입 지점 앞뒤로 보여 줄 시스템 콜 수 */
#define UI_DIFF_FILES    3          /* 출력 차이를 보여 줄 최대 파일 수 */
#define UI_STDERR_LINES  5          /* stderr.log 끝에서 보여 줄 줄 수 */
#define UI_FILE_MAX      (1 << 20)  /* 차이를 볼 때 읽는 파일 크기 한도 (1MB) */

/* 상세 화면 한 줄의 종류 (색 결정용) */
enum {
    UI_K_NORMAL = 0,
    UI_K_HEAD,        /* 제목 */
    UI_K_INJ,         /* 주입한 시스템 콜 */
    UI_K_DIM,         /* 부가 정보 */
    UI_K_ORIGIN,      /* 정상 실행 쪽 내용 */
    UI_K_RUN          /* 이 시나리오 쪽 내용 */
};

/* curses 색 번호: 1~6은 판정(verdict + 1), 그 뒤는 상세 화면용 */
enum {
    UI_PAIR_INJ = V_SILENT + 2,
    UI_PAIR_HEAD
};

typedef struct {
    char text[UI_LINE_LEN];
    int  kind;
} ui_line;

typedef struct {
    ui_line *v;
    int      n, cap;
} ui_lines;

/* ------------------------------------------------------------------ */
/* 상태                                                                */
/* ------------------------------------------------------------------ */

static int      ui_curses;                    /* 1이면 curses 화면 사용 중 */
static int      ui_total;                     /* 전체 시나리오 수 (모르면 0) */
static int      ui_done;                      /* 끝난 시나리오 수 */
static int      ui_counts[V_SILENT + 1];      /* 판정별 개수 */
static scenario ui_sc[MAX_SCENARIOS];
static verdict  ui_v[MAX_SCENARIOS];
static unsigned char ui_has[MAX_SCENARIOS];   /* 1이면 결과를 받음 */
static int      ui_order[MAX_SCENARIOS];      /* 끝난 순서대로 idx */
static pid_t    ui_pid;                       /* ui_init을 부른 프로세스 */
static struct sigaction ui_old_int, ui_old_term;

/* ------------------------------------------------------------------ */
/* 공용 도우미                                                         */
/* ------------------------------------------------------------------ */

static int ui_is_bug(verdict v)
{
    return v == V_SILENT || v == V_CRASH || v == V_HANG;
}

static void ui_run_dir(int idx, char *buf, size_t size)
{
    snprintf(buf, size, "%s/%04d", RUN_ROOT, idx + 1);
}

/* "write#3" 처럼 시스템 콜 이름과 몇 번째 호출인지 */
static void ui_call_name(const scenario *sc, char *buf, size_t size)
{
    snprintf(buf, size, "%s#%d", sysname(sc->sysno), sc->nth);
}

/* "ENOSPC", "short(1)", "SIGINT" 처럼 주입 내용 */
static void ui_inj_name(const scenario *sc, char *buf, size_t size)
{
    const char *name;

    switch (sc->type) {
    case INJ_ERRNO:
        name = strerrorname_np(sc->value);
        if (name != NULL)
            snprintf(buf, size, "%s", name);
        else
            snprintf(buf, size, "errno %d", sc->value);
        break;
    case INJ_SHORT:
        snprintf(buf, size, "short(%d)", sc->value);
        break;
    case INJ_SIGNAL:
        name = sigabbrev_np(sc->value);
        if (name != NULL)
            snprintf(buf, size, "SIG%s", name);
        else
            snprintf(buf, size, "signal %d", sc->value);
        break;
    default:
        snprintf(buf, size, "?");
        break;
    }
}

/* 화면에 그대로 쓰면 안 되는 바이트(제어 문자, 비 ASCII)를 '.'으로 바꿔 복사 */
static void ui_sanitize(char *dst, size_t size, const char *src, size_t len)
{
    size_t i, j = 0;

    for (i = 0; i < len && j + 1 < size; i++) {
        unsigned char c = (unsigned char)src[i];

        if (c == '\t')
            dst[j++] = ' ';
        else if (c < 0x20 || c >= 0x7f)
            dst[j++] = '.';
        else
            dst[j++] = (char)c;
    }
    dst[j] = '\0';
}

static void ui_addf(ui_lines *l, int kind, const char *fmt, ...)
{
    va_list ap;

    if (l->n == l->cap) {
        int cap = l->cap ? l->cap * 2 : 64;
        ui_line *v = realloc(l->v, (size_t)cap * sizeof(*v));

        if (v == NULL)
            return;   /* 메모리가 없으면 그 줄은 버린다 */
        l->v = v;
        l->cap = cap;
    }
    va_start(ap, fmt);
    vsnprintf(l->v[l->n].text, UI_LINE_LEN, fmt, ap);
    va_end(ap);
    l->v[l->n].kind = kind;
    l->n++;
}

static void ui_lines_free(ui_lines *l)
{
    free(l->v);
    l->v = NULL;
    l->n = l->cap = 0;
}

/*
 * 파일을 최대 UI_FILE_MAX 바이트까지 읽는다.
 * 반환: 성공 0, 파일 없음 1, 오류 -1. *buf는 부른 쪽이 free
 */
static int ui_read_file(const char *path, char **buf, size_t *len)
{
    FILE *fp = fopen(path, "re");
    char *p;
    size_t n;

    *buf = NULL;
    *len = 0;
    if (fp == NULL)
        return errno == ENOENT ? 1 : -1;

    p = malloc(UI_FILE_MAX);
    if (p == NULL) {
        fclose(fp);
        return -1;
    }
    n = fread(p, 1, UI_FILE_MAX, fp);
    if (ferror(fp)) {
        free(p);
        fclose(fp);
        return -1;
    }
    fclose(fp);
    *buf = p;
    *len = n;
    return 0;
}

/* ------------------------------------------------------------------ */
/* trace.log                                                          */
/* ------------------------------------------------------------------ */

typedef struct {
    long seq, sysno, arg[3], ret;
    int  nth, inj;
} ui_trace;

static int ui_parse_trace(const char *line, ui_trace *t)
{
    return sscanf(line, "%ld %ld %d %ld %ld %ld %ld %d",
                  &t->seq, &t->sysno, &t->nth,
                  &t->arg[0], &t->arg[1], &t->arg[2],
                  &t->ret, &t->inj) == 8 ? 0 : -1;
}

/* 주입 지점에 도달했는가: 1 도달, 0 도달 못 함, -1 trace.log를 못 읽음 */
static int ui_reached(int idx)
{
    char path[PATH_LEN], line[256];
    FILE *fp;
    ui_trace t;
    int found = 0;

    ui_run_dir(idx, path, sizeof(path));
    strncat(path, "/" TRACE_LOG, sizeof(path) - strlen(path) - 1);
    fp = fopen(path, "re");
    if (fp == NULL)
        return -1;
    while (!found && fgets(line, sizeof(line), fp) != NULL)
        if (ui_parse_trace(line, &t) == 0 && t.inj)
            found = 1;
    fclose(fp);
    return found;
}

/* 인자 하나를 보기 좋게: 작은 수는 10진수, 주소처럼 큰 수는 16진수 */
static void ui_fmt_arg(char *buf, size_t size, long a)
{
    if (a > 0xffff || a < -4096)
        snprintf(buf, size, "0x%lx", (unsigned long)a);
    else
        snprintf(buf, size, "%ld", a);
}

static void ui_fmt_trace(char *buf, size_t size, const ui_trace *t)
{
    char a0[24], a1[24], a2[24], ret[48];
    const char *err;

    ui_fmt_arg(a0, sizeof(a0), t->arg[0]);
    ui_fmt_arg(a1, sizeof(a1), t->arg[1]);
    ui_fmt_arg(a2, sizeof(a2), t->arg[2]);
    if (t->ret < 0 && t->ret >= -4095 && (err = strerrorname_np((int)-t->ret)) != NULL)
        snprintf(ret, sizeof(ret), "-1 %s", err);
    else
        ui_fmt_arg(ret, sizeof(ret), t->ret);   /* brk 등 주소를 돌려주는 호출은 16진수 */

    snprintf(buf, size, "%5ld  %s(%s, %s, %s) = %s%s",
             t->seq, sysname((int)t->sysno), a0, a1, a2, ret,
             t->inj ? "    <== injected" : "");
}

/* 주입 지점 앞뒤의 시스템 콜 흐름 */
static void ui_flow(ui_lines *out, int idx)
{
    char path[PATH_LEN], line[256], text[UI_LINE_LEN];
    ui_trace *v = NULL, t;
    int n = 0, cap = 0, inj = -1, from, to, i;
    FILE *fp;

    ui_run_dir(idx, path, sizeof(path));
    strncat(path, "/" TRACE_LOG, sizeof(path) - strlen(path) - 1);
    fp = fopen(path, "re");
    if (fp == NULL) {
        ui_addf(out, UI_K_DIM, "  (cannot open %s)", path);
        return;
    }
    while (fgets(line, sizeof(line), fp) != NULL) {
        if (ui_parse_trace(line, &t) != 0)
            continue;
        if (n == cap) {
            int ncap = cap ? cap * 2 : 256;
            ui_trace *nv = realloc(v, (size_t)ncap * sizeof(*nv));

            if (nv == NULL)
                break;
            v = nv;
            cap = ncap;
        }
        if (t.inj && inj < 0)
            inj = n;
        v[n++] = t;
    }
    fclose(fp);

    if (n == 0) {
        ui_addf(out, UI_K_DIM, "  (trace.log is empty)");
        free(v);
        return;
    }
    if (inj < 0) {
        ui_addf(out, UI_K_DIM,
                "  injection point was not reached (last %d calls)",
                UI_FLOW_CONTEXT * 2);
        from = n > UI_FLOW_CONTEXT * 2 ? n - UI_FLOW_CONTEXT * 2 : 0;
        to = n;
    } else {
        from = inj > UI_FLOW_CONTEXT ? inj - UI_FLOW_CONTEXT : 0;
        to = inj + UI_FLOW_CONTEXT + 1 < n ? inj + UI_FLOW_CONTEXT + 1 : n;
    }

    if (from > 0)
        ui_addf(out, UI_K_DIM, "  ... (%d earlier calls)", from);
    for (i = from; i < to; i++) {
        ui_fmt_trace(text, sizeof(text), &v[i]);
        ui_addf(out, i == inj ? UI_K_INJ : UI_K_NORMAL, "  %s", text);
    }
    if (to < n)
        ui_addf(out, UI_K_DIM, "  ... (%d more calls)", n - to);
    free(v);
}

/* ------------------------------------------------------------------ */
/* 출력 차이                                                           */
/* ------------------------------------------------------------------ */

/* buf에서 off부터 줄 끝까지를 화면용으로 복사 */
static void ui_copy_line(char *dst, size_t size, const char *buf, size_t len, size_t off)
{
    size_t end = off;

    if (off >= len) {
        snprintf(dst, size, "(end of file)");
        return;
    }
    while (end < len && buf[end] != '\n')
        end++;
    ui_sanitize(dst, size, buf + off, end - off);
}

/*
 * 파일 하나를 정상 실행과 비교해 다르면 out에 적는다.
 * 반환: 다르면 1, 같으면 0
 */
static int ui_diff_file(ui_lines *out, const char *name, int idx)
{
    char pa[PATH_LEN * 2], pb[PATH_LEN * 2], run[PATH_LEN];
    char la[UI_LINE_LEN], lb[UI_LINE_LEN];
    char *a = NULL, *b = NULL;
    size_t na, nb, i, line = 1, start = 0;
    int ra, rb, diff = 1;

    ui_run_dir(idx, run, sizeof(run));
    snprintf(pa, sizeof(pa), "%s/%s", UI_ORIGIN, name);
    snprintf(pb, sizeof(pb), "%s/%s", run, name);
    ra = ui_read_file(pa, &a, &na);
    rb = ui_read_file(pb, &b, &nb);

    if (ra != 0 || rb != 0) {
        if (ra == 1 && rb == 1)
            diff = 0;
        else if (ra == 1)
            ui_addf(out, UI_K_RUN, "  %s: exists only in this run", name);
        else if (rb == 1)
            ui_addf(out, UI_K_ORIGIN, "  %s: missing in this run (exists in origin)", name);
        else
            ui_addf(out, UI_K_DIM, "  %s: cannot read", name);
        goto out;
    }

    for (i = 0; i < na && i < nb && a[i] == b[i]; i++) {
        if (a[i] == '\n') {
            line++;
            start = i + 1;
        }
    }
    if (i == na && i == nb) {
        diff = 0;
        goto out;
    }

    ui_addf(out, UI_K_NORMAL, "  %s: differs from line %zu (origin %zu bytes, this run %zu bytes)",
            name, line, na, nb);
    ui_copy_line(la, sizeof(la), a, na, start);
    ui_copy_line(lb, sizeof(lb), b, nb, start);
    ui_addf(out, UI_K_ORIGIN, "    - origin:   %s", la);
    ui_addf(out, UI_K_RUN, "    + this run: %s", lb);

out:
    free(a);
    free(b);
    return diff;
}

static int ui_is_log(const char *name)
{
    return strcmp(name, STDOUT_LOG) == 0 || strcmp(name, STDERR_LOG) == 0 ||
           strcmp(name, TRACE_LOG) == 0;
}

/* dir_b에 같은 이름이 있는가 */
static int ui_exists_in(const char *dir, const char *name)
{
    char path[PATH_LEN * 2];
    struct stat st;

    snprintf(path, sizeof(path), "%s/%s", dir, name);
    return lstat(path, &st) == 0;
}

/*
 * stdout.log와 최상위 출력 파일을 정상 실행과 비교한다.
 * (하위 폴더까지의 정확한 비교는 verdict.c의 outputs_equal이 한다)
 */
static void ui_diff(ui_lines *out, int idx)
{
    char run[PATH_LEN];
    const char *dirs[2];
    int shown = 0, d;

    ui_run_dir(idx, run, sizeof(run));
    dirs[0] = UI_ORIGIN;
    dirs[1] = run;

    shown += ui_diff_file(out, STDOUT_LOG, idx);

    /* 정상 실행 쪽 파일, 그다음 이 시나리오에만 있는 파일 */
    for (d = 0; d < 2 && shown < UI_DIFF_FILES; d++) {
        DIR *dir = opendir(dirs[d]);
        struct dirent *ent;

        if (dir == NULL)
            continue;
        while (shown < UI_DIFF_FILES && (ent = readdir(dir)) != NULL) {
            if (ent->d_name[0] == '.' &&
                (ent->d_name[1] == '\0' || strcmp(ent->d_name, "..") == 0))
                continue;
            if (ui_is_log(ent->d_name))
                continue;
            if (d == 1 && ui_exists_in(UI_ORIGIN, ent->d_name))
                continue;   /* 이미 d == 0에서 비교함 */
            shown += ui_diff_file(out, ent->d_name, idx);
        }
        closedir(dir);
    }

    if (shown == 0)
        ui_addf(out, UI_K_DIM, "  no difference in stdout.log and output files");
}

/* stderr.log 끝부분 */
static void ui_stderr_tail(ui_lines *out, int idx)
{
    char path[PATH_LEN * 2], run[PATH_LEN], text[UI_LINE_LEN];
    char *buf;
    size_t len, starts[UI_STDERR_LINES];
    int n = 0, i;

    ui_run_dir(idx, run, sizeof(run));
    snprintf(path, sizeof(path), "%s/%s", run, STDERR_LOG);
    if (ui_read_file(path, &buf, &len) != 0) {
        ui_addf(out, UI_K_DIM, "  (cannot read stderr.log)");
        return;
    }
    if (len > 0 && buf[len - 1] == '\n')
        len--;
    if (len == 0) {
        ui_addf(out, UI_K_DIM, "  (empty)");
        free(buf);
        return;
    }

    /* 뒤에서부터 줄 시작 위치를 모은다 */
    for (i = (int)len; i >= 0 && n < UI_STDERR_LINES; i--) {
        if (i == 0 || buf[i - 1] == '\n')
            starts[n++] = (size_t)i;
    }
    for (i = n - 1; i >= 0; i--) {
        ui_copy_line(text, sizeof(text), buf, len, starts[i]);
        ui_addf(out, UI_K_NORMAL, "  %s", text);
    }
    free(buf);
}

/* 상세 화면 내용 전체 */
static void ui_build_detail(ui_lines *out, int idx)
{
    char call[64], inj[32], run[PATH_LEN];
    int reached = ui_reached(idx);

    ui_call_name(&ui_sc[idx], call, sizeof(call));
    ui_inj_name(&ui_sc[idx], inj, sizeof(inj));
    ui_run_dir(idx, run, sizeof(run));

    ui_addf(out, UI_K_HEAD, "Scenario %04d: %s %s -> %s",
            idx + 1, call, inj, verdict_name(ui_v[idx]));
    ui_addf(out, UI_K_DIM, "folder: %s%s", run,
            reached == 0 ? "   (injection point was not reached)" : "");
    ui_addf(out, UI_K_NORMAL, "");
    ui_addf(out, UI_K_HEAD, "[System call flow]");
    ui_flow(out, idx);
    ui_addf(out, UI_K_NORMAL, "");
    ui_addf(out, UI_K_HEAD, "[Output difference from origin]");
    ui_diff(out, idx);
    ui_addf(out, UI_K_NORMAL, "");
    ui_addf(out, UI_K_HEAD, "[stderr.log, last lines]");
    ui_stderr_tail(out, idx);
}

/* ------------------------------------------------------------------ */
/* 텍스트 모드                                                         */
/* ------------------------------------------------------------------ */

static void ui_print_counts(FILE *fp)
{
    int v;

    for (v = V_OK; v <= V_SILENT; v++)
        fprintf(fp, "%s%s %d", v == V_OK ? "" : " / ",
                verdict_name((verdict)v), ui_counts[v]);
    fprintf(fp, "\n");
}

/* 버그 의심 목록 (텍스트 모드 리포트, curses 종료 후 요약에서 같이 씀) */
static void ui_print_bugs(FILE *fp)
{
    char call[64], inj[32], run[PATH_LEN];
    int i, nbugs = 0;

    for (i = 0; i < MAX_SCENARIOS; i++)
        if (ui_has[i] && ui_is_bug(ui_v[i]))
            nbugs++;

    fprintf(fp, "\n버그 의심 (Silent failure / Crash / Hang): %d개\n", nbugs);
    for (i = 0; i < MAX_SCENARIOS; i++) {
        ui_lines diff = { 0 };

        if (!ui_has[i] || !ui_is_bug(ui_v[i]))
            continue;
        ui_call_name(&ui_sc[i], call, sizeof(call));
        ui_inj_name(&ui_sc[i], inj, sizeof(inj));
        ui_run_dir(i, run, sizeof(run));
        fprintf(fp, "  %04d  %-14s %-10s -> %-14s [%s]\n",
                i + 1, call, inj, verdict_name(ui_v[i]), run);

        /* Silent failure는 어디가 달라졌는지 첫 차이만 보여 준다 */
        if (ui_v[i] == V_SILENT) {
            ui_diff(&diff, i);
            if (diff.n > 0)
                fprintf(fp, "        %s\n", diff.v[0].text + 2);
            ui_lines_free(&diff);
        }
    }
}

static void ui_text_update(int idx)
{
    char call[64], inj[32];

    ui_call_name(&ui_sc[idx], call, sizeof(call));
    ui_inj_name(&ui_sc[idx], inj, sizeof(inj));
    if (ui_total > 0)
        fprintf(stderr, "[%4d/%d] ", ui_done, ui_total);
    else
        fprintf(stderr, "[%4d] ", ui_done);
    fprintf(stderr, "%04d %-14s %-10s -> %s\n",
            idx + 1, call, inj, verdict_name(ui_v[idx]));
}

static void ui_text_report(void)
{
    char call[64], inj[32];
    int i, reached;

    fflush(stderr);
    printf("\n== Syscall Vaccine 결과: 시나리오 %d개 ==\n", ui_done);
    /* 한글은 화면 폭과 바이트 수가 달라 %-14s로 맞출 수 없으므로 직접 띄운다 */
    printf("번호  시스템 콜      주입          판정\n");
    for (i = 0; i < MAX_SCENARIOS; i++) {
        if (!ui_has[i])
            continue;
        ui_call_name(&ui_sc[i], call, sizeof(call));
        ui_inj_name(&ui_sc[i], inj, sizeof(inj));
        reached = ui_reached(i);
        printf("%04d  %-14s %-10s -> %s%s\n", i + 1, call, inj,
               verdict_name(ui_v[i]),
               reached == 0 ? "  (주입 지점에 도달하지 않음)" : "");
    }
    printf("\n합계: ");
    ui_print_counts(stdout);
    ui_print_bugs(stdout);
    fflush(stdout);
}

/* ------------------------------------------------------------------ */
/* curses 모드                                                         */
/* ------------------------------------------------------------------ */

static attr_t ui_verdict_attr(verdict v)
{
    attr_t a = COLOR_PAIR((short)(v + 1));

    if (ui_is_bug(v))
        a |= A_BOLD;
    return a;
}

static attr_t ui_kind_attr(int kind)
{
    switch (kind) {
    case UI_K_HEAD:   return COLOR_PAIR(UI_PAIR_HEAD) | A_BOLD;
    case UI_K_INJ:    return COLOR_PAIR(UI_PAIR_INJ) | A_BOLD;
    case UI_K_DIM:    return A_DIM;
    case UI_K_ORIGIN: return COLOR_PAIR(V_SILENT + 1);   /* 빨강 */
    case UI_K_RUN:    return COLOR_PAIR(V_OK + 1);       /* 초록 */
    default:          return A_NORMAL;
    }
}

/* y행에 문자열을 화면 너비만큼만 쓴다 */
static void ui_put(int y, int x, attr_t attr, const char *s)
{
    if (y < 0 || y >= LINES || x >= COLS)
        return;
    attron(attr);
    mvaddnstr(y, x, s, COLS - x);
    attroff(attr);
}

/* 판정별 개수 한 줄 */
static void ui_draw_counts(int y)
{
    char buf[64];
    int v, x = 1;

    for (v = V_OK; v <= V_SILENT && x < COLS; v++) {
        int len = snprintf(buf, sizeof(buf), "%s %d", verdict_name((verdict)v), ui_counts[v]);

        ui_put(y, x, ui_verdict_attr((verdict)v), buf);
        x += len + 3;
    }
}

/* 시나리오 한 줄: "0012  write#3        ENOSPC      Silent failure" */
static void ui_draw_row(int y, int idx, int selected)
{
    char call[64], inj[32], buf[160];
    attr_t base = selected ? A_REVERSE : A_NORMAL;

    ui_call_name(&ui_sc[idx], call, sizeof(call));
    ui_inj_name(&ui_sc[idx], inj, sizeof(inj));
    snprintf(buf, sizeof(buf), " %04d  %-14s %-11s ", idx + 1, call, inj);

    move(y, 0);
    clrtoeol();
    if (selected) {
        attron(A_REVERSE);
        mvhline(y, 0, ' ', COLS);
        attroff(A_REVERSE);
    }
    ui_put(y, 0, base, buf);
    ui_put(y, (int)strlen(buf), base | ui_verdict_attr(ui_v[idx]), verdict_name(ui_v[idx]));
}

/* 실행 중 화면 */
static void ui_draw_progress(void)
{
    char buf[128];
    int width, filled, i, y;

    erase();
    ui_put(0, 1, COLOR_PAIR(UI_PAIR_HEAD) | A_BOLD, "Syscall Vaccine - running scenarios");

    width = COLS - 20;
    if (width > 50)
        width = 50;
    if (width > 0) {
        filled = ui_total > 0 ? ui_done * width / ui_total : 0;
        mvaddch(2, 1, '[');
        for (i = 0; i < width; i++)
            addch(i < filled ? '#' : '.');
        addch(']');
    }
    if (ui_total > 0)
        snprintf(buf, sizeof(buf), " %d / %d", ui_done, ui_total);
    else
        snprintf(buf, sizeof(buf), " %d done", ui_done);
    ui_put(2, width > 0 ? width + 3 : 1, A_BOLD, buf);

    ui_draw_counts(4);
    ui_put(6, 1, A_DIM, "Recently finished:");

    /* 가장 최근에 끝난 것부터 아래로 */
    for (y = 7, i = ui_done - 1; y < LINES && i >= 0; y++, i--)
        ui_draw_row(y, ui_order[i], 0);

    refresh();
}

/* 상세 화면. q / Esc / 왼쪽 화살표로 목록에 돌아간다 */
static void ui_detail(int idx)
{
    ui_lines l = { 0 };
    int top = 0, ch, y, page, done = 0;

    ui_build_detail(&l, idx);

    while (!done) {
        page = LINES - 1;
        if (top > l.n - page)
            top = l.n - page;
        if (top < 0)
            top = 0;

        erase();
        for (y = 0; y < page && top + y < l.n; y++)
            ui_put(y, 0, ui_kind_attr(l.v[top + y].kind), l.v[top + y].text);
        ui_put(LINES - 1, 0, A_REVERSE,
               " Up/Down/PgUp/PgDn: scroll   q/Esc/Left: back to list ");
        refresh();

        ch = getch();
        switch (ch) {
        case KEY_UP: case 'k':      top--; break;
        case KEY_DOWN: case 'j':    top++; break;
        case KEY_PPAGE: case 'b':   top -= page; break;
        case KEY_NPAGE: case ' ':   top += page; break;
        case KEY_HOME: case 'g':    top = 0; break;
        case KEY_END: case 'G':     top = l.n; break;
        case 'q': case 27: case KEY_LEFT: case KEY_BACKSPACE: case 'h':
            done = 1;
            break;
        default:
            break;   /* KEY_RESIZE 등: 다시 그린다 */
        }
    }
    ui_lines_free(&l);
}

/* 실행이 끝난 뒤의 목록 화면 */
static void ui_browse(void)
{
    static int list[MAX_SCENARIOS];
    int n, sel = 0, top = 0, only_bugs = 0, ch, i, y, rows, quit = 0;
    char buf[160];

    flushinp();   /* 실행 중에 눌린 키는 버린다 */

    while (!quit) {
        n = 0;
        for (i = 0; i < MAX_SCENARIOS; i++)
            if (ui_has[i] && (!only_bugs || ui_is_bug(ui_v[i])))
                list[n++] = i;

        rows = LINES - 4;
        if (rows < 1)
            rows = 1;
        if (sel >= n)
            sel = n - 1;
        if (sel < 0)
            sel = 0;
        if (sel < top)
            top = sel;
        if (sel >= top + rows)
            top = sel - rows + 1;

        erase();
        snprintf(buf, sizeof(buf), "Syscall Vaccine - %d scenarios%s",
                 ui_done, only_bugs ? "  [bugs only]" : "");
        ui_put(0, 1, COLOR_PAIR(UI_PAIR_HEAD) | A_BOLD, buf);
        ui_draw_counts(1);
        snprintf(buf, sizeof(buf), " %-4s  %-14s %-11s %s", "No.", "syscall", "inject", "verdict");
        ui_put(2, 0, A_UNDERLINE, buf);

        if (n == 0)
            ui_put(3, 1, A_DIM, only_bugs ? "No bugs found." : "No scenarios.");
        for (y = 0; y < rows && top + y < n; y++)
            ui_draw_row(3 + y, list[top + y], top + y == sel);

        ui_put(LINES - 1, 0, A_REVERSE,
               " Up/Down: move   Enter: detail   f: bugs only on/off   q: quit ");
        refresh();

        ch = getch();
        switch (ch) {
        case KEY_UP: case 'k':      sel--; break;
        case KEY_DOWN: case 'j':    sel++; break;
        case KEY_PPAGE: case 'b':   sel -= rows; break;
        case KEY_NPAGE: case ' ':   sel += rows; break;
        case KEY_HOME: case 'g':    sel = 0; break;
        case KEY_END: case 'G':     sel = n - 1; break;
        case 'f':
            only_bugs = !only_bugs;
            sel = top = 0;
            break;
        case '\n': case '\r': case KEY_ENTER: case KEY_RIGHT: case 'l':
            if (n > 0)
                ui_detail(list[sel]);
            break;
        case 'q': case 27:
            quit = 1;
            break;
        default:
            break;
        }
    }
}

/* Ctrl-C 등으로 끝날 때 터미널을 원래대로 돌려 놓는다 */
static void ui_on_signal(int sig)
{
    if (ui_curses && getpid() == ui_pid)
        endwin();
    signal(sig, SIG_DFL);
    raise(sig);
}

static int ui_curses_start(void)
{
    struct sigaction sa;

    if (!isatty(STDIN_FILENO) || !isatty(STDOUT_FILENO))
        return -1;
    if (newterm(NULL, stdout, stdin) == NULL)
        return -1;

    cbreak();
    noecho();
    keypad(stdscr, TRUE);
    curs_set(0);
    set_escdelay(25);
    if (has_colors()) {
        start_color();
        use_default_colors();
        init_pair(V_OK + 1,       COLOR_GREEN,   -1);
        init_pair(V_HANDLED + 1,  COLOR_CYAN,    -1);
        init_pair(V_EXPECTED + 1, COLOR_BLUE,    -1);
        init_pair(V_CRASH + 1,    COLOR_MAGENTA, -1);
        init_pair(V_HANG + 1,     COLOR_YELLOW,  -1);
        init_pair(V_SILENT + 1,   COLOR_RED,     -1);
        init_pair(UI_PAIR_INJ,    COLOR_BLACK,   COLOR_YELLOW);
        init_pair(UI_PAIR_HEAD,   COLOR_WHITE,   -1);
    }

    memset(&sa, 0, sizeof(sa));
    sa.sa_handler = ui_on_signal;
    sigemptyset(&sa.sa_mask);
    sigaction(SIGINT, &sa, &ui_old_int);
    sigaction(SIGTERM, &sa, &ui_old_term);
    return 0;
}

static void ui_curses_stop(void)
{
    endwin();
    sigaction(SIGINT, &ui_old_int, NULL);
    sigaction(SIGTERM, &ui_old_term, NULL);
    ui_curses = 0;
}

/* ------------------------------------------------------------------ */
/* svac.h 함수                                                         */
/* ------------------------------------------------------------------ */

/* use_curses가 0이면 텍스트 리포트 모드 */
void ui_init(int use_curses)
{
    scenario *list = NULL;
    int n;

    ui_pid = getpid();
    ui_done = 0;
    memset(ui_counts, 0, sizeof(ui_counts));
    memset(ui_has, 0, sizeof(ui_has));

    /*
     * 전체 시나리오 수는 인자로 오지 않는다. main이 쓴 것과 같은
     * origin/trace.log로 plan_scenarios를 한 번 더 불러 센다.
     */
    n = plan_scenarios(UI_ORIGIN "/" TRACE_LOG, &list);
    ui_total = n > 0 ? n : 0;
    free(list);

    ui_curses = 0;
    if (use_curses) {
        if (ui_curses_start() == 0) {
            ui_curses = 1;
            ui_draw_progress();
        } else {
            fprintf(stderr, "svac: 터미널이 아니어서 텍스트 리포트로 출력합니다\n");
        }
    }
}

/* 시나리오 하나가 끝날 때마다 (끝난 순서대로) 불린다 */
void ui_update(int idx, const scenario *sc, verdict v)
{
    if (idx < 0 || idx >= MAX_SCENARIOS || sc == NULL || ui_has[idx])
        return;

    ui_sc[idx] = *sc;
    ui_v[idx] = v;
    ui_has[idx] = 1;
    if ((int)v >= V_OK && v <= V_SILENT)
        ui_counts[v]++;
    ui_order[ui_done++] = idx;

    if (ui_curses)
        ui_draw_progress();
    else
        ui_text_update(idx);
}

void ui_finish(void)
{
    if (!ui_curses) {
        ui_text_report();
        return;
    }

    ui_browse();
    ui_curses_stop();

    /* curses 화면은 사라지므로 요약을 터미널에 남긴다 */
    printf("Syscall Vaccine: 시나리오 %d개\n", ui_done);
    ui_print_counts(stdout);
    ui_print_bugs(stdout);
    printf("\n자세한 결과: %s/ (--text 옵션으로 전체 표를 볼 수 있음)\n", RUN_ROOT);
    fflush(stdout);
}
