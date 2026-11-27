/*
 * svac.h - Syscall Vaccine 공통 헤더
 *
 * 세 파트(engine / explorer / verdict·ui)가 이 헤더만 보고 개발한다.
 * 구조체, enum, 함수 모양을 바꿀 때는 svac.h만 고치는 PR을 따로 올리고
 * 팀원 모두 확인한 뒤 합친다. (README "협업 규칙" 참고)
 */
#ifndef SVAC_H
#define SVAC_H

#include <sys/types.h>
#include <sys/syscall.h>   /* SYS_openat, SYS_read, SYS_write, SYS_close */

/* ------------------------------------------------------------------ */
/* 상수                                                                */
/* ------------------------------------------------------------------ */

#define MAX_SCENARIOS 1024
#define PATH_LEN      256
#define RUN_ROOT      "svac-runs"      /* 실행 결과를 모으는 폴더 */
#define ORIGIN_DIR    "origin"         /* 정상 실행 폴더 이름 */

#define STDOUT_LOG    "stdout.log"
#define STDERR_LOG    "stderr.log"
#define TRACE_LOG     "trace.log"

#define DEFAULT_JOBS     4             /* -j 기본값: 동시 실행 수 */
#define DEFAULT_TIMEOUT  3             /* -t 기본값: 시나리오 하나 제한 시간(초) */

/* svac 자체의 종료 코드 */
#define SVAC_EXIT_CLEAN  0             /* Silent failure / Crash / Hang 없음 */
#define SVAC_EXIT_BUGS   1             /* 위 셋 중 하나 이상 발견 */
#define SVAC_EXIT_ERROR  2             /* 사용법 오류, 실행 실패 */

/* ------------------------------------------------------------------ */
/* 시나리오                                                            */
/* ------------------------------------------------------------------ */

/* 주입 종류. 숫자로 주고받으므로 순서를 바꾸지 않는다. */
typedef enum {
    INJ_ERRNO  = 0,   /* 에러 반환: value = errno (양수, 예: ENOSPC) */
    INJ_SHORT  = 1,   /* 부분 I/O: value = 줄인 뒤의 새 count (예: 1) */
    INJ_SIGNAL = 2    /* 시그널 주입: value = 시그널 번호 (예: SIGINT) */
} inj_type;

/*
 * 시나리오 생성 규칙 (plan_scenarios가 따름)
 *   openat : ENOENT
 *   read   : EIO, EINTR, 부분 I/O(count -> 1)
 *   write  : ENOSPC, EIO, 부분 I/O(count -> 1)
 *   close  : EIO
 *   시그널 : 첫 번째 read에 SIGINT, 첫 번째 write에 SIGPIPE
 * 정상 실행에 나온 위 시스템 콜의 "모든 호출"마다 해당 실패를 하나씩 만든다.
 * 시나리오 수가 MAX_SCENARIOS를 넘으면 앞에서부터 MAX_SCENARIOS개만 쓴다.
 */

/* 시나리오 1개 = "어떤 시스템 콜의 몇 번째 호출을, 어떻게 바꿀 것인가" */
typedef struct {
    int      sysno;   /* 커널 시스템 콜 번호 (SYS_write 등) */
    int      nth;     /* 그 시스템 콜의 몇 번째 호출인지. 1부터 셈 */
    inj_type type;
    int      value;   /* 의미는 type에 따라 다름 (위 inj_type 주석 참고) */
} scenario;

/* ------------------------------------------------------------------ */
/* 실행 결과 (tracer -> 메인, pipe로 구조체를 그대로 write/read)        */
/* ------------------------------------------------------------------ */

typedef struct {
    int status;       /* waitpid가 준 값 그대로. 해석은 verdict가 함 */
    int timed_out;    /* 1이면 제한 시간 초과로 SIGKILL 당함 */
    int injected;     /* 1이면 주입 지점(nth번째 호출)에 실제로 도달함 */
} run_result;

/* ------------------------------------------------------------------ */
/* 판정                                                                */
/* ------------------------------------------------------------------ */

/* 숫자로 주고받으므로 순서를 바꾸지 않는다. */
typedef enum {
    V_OK       = 0,   /* exit 0, 출력이 정상 실행과 같음 */
    V_HANDLED  = 1,   /* exit != 0, 실패를 감지하고 종료 */
    V_EXPECTED = 2,   /* 주입한 시그널로 종료 */
    V_CRASH    = 3,   /* 주입하지 않은 시그널로 종료 */
    V_HANG     = 4,   /* 제한 시간 초과 */
    V_SILENT   = 5    /* exit 0인데 출력이 정상 실행과 다름 */
} verdict;

/* ------------------------------------------------------------------ */
/* engine.c, regs.c  (주입 엔진)                                       */
/* ------------------------------------------------------------------ */

/*
 * workdir에서 argv를 실행하고 sc대로 실패를 주입한다.
 *  - sc == NULL이면 주입 없이 정상 실행 (정상 기록용)
 *  - workdir 안에 stdout.log, stderr.log, trace.log를 남긴다
 *  - trace.log 한 줄 형식: "seq sysno nth arg0 arg1 arg2 ret inj"
 *      seq  : 1부터 증가하는 전체 순번
 *      nth  : 그 시스템 콜 종류의 몇 번째 호출인지 (1부터)
 *      arg/ret : 10진수 (long). ret는 주입 후 프로그램이 받은 값
 *      inj  : 이 호출에 주입했으면 1, 아니면 0
 *  - 모든 시스템 콜을 기록한다. 횟수는 대상의 execve가 끝난 뒤부터 센다
 * 반환: 성공 0, 실패 -1 (결과는 *out에 채움)
 */
int engine_run(const char *workdir, char *const argv[],
               const scenario *sc, run_result *out);

/* ------------------------------------------------------------------ */
/* explorer.c  (시나리오 생성 · 실행)                                   */
/* ------------------------------------------------------------------ */

/*
 * 정상 실행의 trace.log를 읽어 시나리오 목록을 만든다.
 * *out_list는 malloc으로 할당하며, free는 부른 쪽(main.c)이 한다.
 * 반환: 시나리오 개수, 실패 -1
 */
int plan_scenarios(const char *trace_path, scenario **out_list);

/*
 * 시나리오 n개를 최대 max_jobs개씩 동시에 실행한다.
 * i번째 결과는 results[i]에 채운다. 시나리오 폴더는 RUN_ROOT/%04d (i+1).
 * 반환: 성공 0, 실패 -1
 */
int run_all(char *const argv[], scenario *list, int n,
            int max_jobs, int timeout_sec, run_result *results);

/* ------------------------------------------------------------------ */
/* verdict.c  (판정)                                                   */
/* ------------------------------------------------------------------ */

/* origin_dir(정상 실행)과 run_dir(시나리오)을 비교해 판정한다. */
verdict judge(const scenario *sc, const run_result *r,
              const char *origin_dir, const char *run_dir);

/* 화면 표시용 이름: "OK", "Handled", ..., "Silent failure" */
const char *verdict_name(verdict v);

/* ------------------------------------------------------------------ */
/* ui.c  (화면 · 리포트)                                               */
/* ------------------------------------------------------------------ */

void ui_init(int use_curses);          /* 0이면 텍스트 리포트 모드 */
void ui_update(int idx, const scenario *sc, verdict v);
void ui_finish(void);

/* ------------------------------------------------------------------ */
/* util.c  (공용 도우미, 담당: 주입 엔진)                              */
/* ------------------------------------------------------------------ */

/* 시스템 콜 번호 -> 이름 ("openat", "write" ...). 모르면 "?" */
const char *sysname(int sysno);

#endif /* SVAC_H */
