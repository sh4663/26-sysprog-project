# Syscall Vaccine

> 시스템 콜 실패를 자동으로 주입해, 숨은 에러 처리 버그를 찾는 도구

ELEC462 시스템 프로그래밍 팀 프로젝트 · Team 16 (박성해, 배한결, 이민석)

## 소개

```c
while ((n = read(in, buf, BUFSIZE)) > 0)
    write(out, buf, n);   /* 반환값을 확인하지 않음 */
```

이 코드는 평소에는 항상 정상 동작합니다. 하지만 디스크가 가득 차서 `write()`가 실패하면, 출력 파일은 잘렸는데 프로그램은 `exit(0)`으로 성공을 보고합니다. 이런 **silent failure**는 시스템 콜이 실패하지 않는 일반적인 테스트로는 발견되지 않습니다.

Syscall Vaccine은 대상 프로그램을 `ptrace`로 실행하면서 시스템 콜을 하나씩 일부러 실패시키고, 프로그램이 그 실패를 제대로 처리하는지 판정합니다.

## 주요 기능

1. **시나리오 자동 생성** · 프로그램이 부르는 시스템 콜마다 실패 경우를 자동으로 만듭니다.
2. **실패 주입** · 에러 반환(ENOENT, EIO, ENOSPC, EINTR), 부분 읽기·쓰기, 시그널(SIGINT, SIGPIPE)
3. **자동 판정** · 정상 실행과 종료 코드·출력 파일을 비교해 결과를 판정합니다.
4. **결과 화면** · curses로 시나리오 목록, 시스템 콜 흐름, 출력 차이를 보여줍니다.

| 판정 | 의미 |
| --- | --- |
| Handled | 실패를 감지하고 에러와 함께 종료 (exit ≠ 0) |
| OK | 실패를 흡수하고 출력도 정상과 같음 |
| Expected | 주입한 시그널로 종료 |
| Crash | 주입하지 않은 시그널로 종료 (SIGSEGV 등) |
| Hang | 제한 시간 초과 |
| **Silent failure** | exit 0인데 출력이 정상 실행과 다름 |

## 동작 원리

```
메인 프로세스 (curses UI, 시나리오 관리)
   │ fork            ▲ pipe (결과 보고)
   ▼                 │
tracer × N  ── ptrace로 시스템 콜 조작, 타임아웃 시 SIGKILL
   │ fork + exec (PTRACE_TRACEME)
   ▼
대상 프로그램  ── dup2로 fd 0 → /dev/null, fd 1·2 → 로그 파일
```

- **실행 전 멈춤:** 시스템 콜 번호를 바꿔 커널이 실제로 실행하지 않게 합니다.
- **실행 후 멈춤:** 반환값을 `-errno`로 덮어씁니다. libc가 이를 `-1`과 `errno`로 바꿔 프로그램에 돌려줍니다.

## 사용하는 시스템 콜 · 라이브러리

| 시스템 콜 | 용도 |
| --- | --- |
| `ptrace` | 시스템 콜 가로채기, 반환값 조작 |
| `fork` · `execvp` · `waitpid` | 시나리오마다 실행, 종료 상태 확인 |
| `pipe` · `dup2` · `poll` | 결과 전달, 출력 재지정 |
| `open` · `read` · `write` · `stat` · `mkdir` | 출력 파일 비교, 시나리오별 작업 폴더 |
| `signal` · `alarm` · `kill` | 시간 초과 처리 |
| ncurses (라이브러리) | 결과 화면 |

## 개발 환경

- Ubuntu 24.04 (x86_64, arm64)
- gcc, make, libncurses-dev

```bash
sudo apt install build-essential libncurses-dev
```

## 빌드

```bash
make
```

## 실행

```bash
./svac [옵션] 대상프로그램 [인자...]

# 예시: 버그가 있는 복사 프로그램 검사
./svac ./targets/mycp_bug in.txt out.txt
```

| 옵션 | 기본값 | 의미 |
| --- | --- | --- |
| `-j N` | 4 | 동시에 실행할 시나리오 수 |
| `-t 초` | 3 | 시나리오 하나의 제한 시간 |
| `--text` | | curses 화면 대신 텍스트 리포트로 출력 |

| 종료 코드 | 의미 |
| --- | --- |
| 0 | Silent failure, Crash, Hang이 하나도 없음 |
| 1 | 위 셋 중 하나 이상 발견 |
| 2 | 사용법 오류 또는 실행 실패 |

**대상 프로그램 조건**

- 실행할 때마다 결과가 같은(결정적인) 프로그램이어야 합니다. svac는 정상 실행을 2번 해서 다르면 경고합니다.
- `-static`으로 빌드한 프로그램을 권장합니다. 동적 링크 프로그램은 로더가 여는 파일(libc 등)까지 시나리오에 포함됩니다.
- 대상이 만드는 자식 프로세스는 추적하지 않습니다.

## 데모

`targets/`에 있는 복사 프로그램 두 개로 차이를 확인할 수 있습니다. svac는 현재 폴더에 `svac-runs/`를 만들고, 출력 파일(`out.txt`)이 현재 폴더에 없어야 하므로 빈 폴더에서 실행합니다.

```bash
make
mkdir -p /tmp/svac-demo && cd /tmp/svac-demo

# 1. 버그 있는 버전: write 반환값을 확인하지 않음 → Silent failure 발견, 종료 코드 1
~/26-sysprog-project/svac --text ~/26-sysprog-project/targets/mycp_bug \
    ~/26-sysprog-project/targets/sample.txt out.txt

# 2. 고친 버전: 같은 시나리오에서 버그 없음, 종료 코드 0
rm -rf svac-runs
~/26-sysprog-project/svac --text ~/26-sysprog-project/targets/mycp_fixed \
    ~/26-sysprog-project/targets/sample.txt out.txt

# 3. curses 화면으로 보기 (q로 종료)
rm -rf svac-runs
~/26-sysprog-project/svac ~/26-sysprog-project/targets/mycp_bug \
    ~/26-sysprog-project/targets/sample.txt out.txt
```

(레포를 `~/26-sysprog-project`에 clone했다고 가정한 경로입니다.)

| 테스트 대상 | 내용 | 기대 결과 |
| --- | --- | --- |
| `mycp_bug` | `write` 반환값을 확인하지 않는 복사 | Silent failure 발견, exit 1 |
| `mycp_fixed` | 부분 쓰기·에러를 처리하도록 고친 복사 | 버그 없음, exit 0 |
| `mycat_crash` | `fopen` 실패를 확인하지 않는 cat (NULL 역참조) | Crash 발견, exit 1 |
| `nondet` | 실행마다 결과가 달라지는 프로그램 | 결정성 경고 |

### 스크린샷

**curses 결과 화면** · `mycp_bug`의 시나리오 45개 중 30개가 Silent failure로 판정됩니다.

![curses 결과 목록](docs/screenshots/01_curses_list.png)

**시나리오 상세 화면 (Enter)** · 첫 번째 `write`에 `ENOSPC`를 주입한 시점(노란 줄)과, 정상 실행 대비 출력 파일이 어디서부터 달라졌는지 보여줍니다. stderr가 비어 있어 프로그램이 실패를 알리지 않았음을 알 수 있습니다.

![시나리오 상세](docs/screenshots/02_scenario_detail.png)

**고친 버전 (`--text`)** · `mycp_fixed`는 같은 45개 시나리오에서 Silent failure 0개 (Handled 22, OK 21, Expected 2).

![mycp_fixed 텍스트 리포트](docs/screenshots/03_fixed_text_report.png)

**Crash 탐지** · `mycat_crash`는 `openat`에 `ENOENT`를 넣으면 NULL 역참조로 죽어 Crash로 판정됩니다.

![mycat_crash 텍스트 리포트](docs/screenshots/04_mycat_crash.png)

### 자동 검사

```bash
make check
```

위 네 대상으로 svac를 실행해 종료 코드와 경고가 기대와 같은지 확인하고, 대상마다 `PASS`/`FAIL`을 출력합니다 (`tests/check.c`).

## 폴더 구조

```
.
├── svac.h        공통 헤더 (구조체, 함수 선언)
├── main.c        옵션 처리, 전체 흐름
├── engine.c      ptrace 주입 엔진
├── regs.c        아키텍처별 레지스터 접근
├── regs.h        레지스터 접근 함수 선언
├── explorer.c    시나리오 생성 · 동시 실행 · 타임아웃
├── verdict.c     결과 판정
├── ui.c          curses 화면 · 텍스트 리포트
├── util.c        공용 도우미 (sysname 등)
├── targets/      테스트용 프로그램 (mycp_bug, mycp_fixed, mycat_crash, nondet, sample.txt)
├── tests/        자동 검사 프로그램 (check.c, make check로 실행)
├── Makefile
└── README.md
```

## 팀 · 역할

| 이름 | 담당 |
| --- | --- |
| 박성해 | 시나리오 생성 · 실행 (`explorer.c`), 전체 흐름 (`main.c`), `Makefile` |
| 배한결 | ptrace 주입 엔진 (`engine.c`, `regs.c`), 공용 도우미 (`util.c`) |
| 이민석 | 판정 · 화면 (`verdict.c`, `ui.c`), 테스트 대상 프로그램 (`targets/`), 자동 검사 (`tests/`) |

`svac.h`와 `README.md`는 셋이 함께 관리합니다.

## 협업 규칙

### 브랜치 · PR

- `main`에는 직접 push하지 않고, 브랜치(`feat/engine`, `feat/explorer`, `feat/ui`)에서 작업한 뒤 Pull Request로 합칩니다.
- 각자 자기 파트 파일만 수정합니다.
- `svac.h`를 바꿀 때는 `svac.h`만 고치는 PR을 따로 올리고, 팀원 모두 확인한 뒤 합칩니다.
- 커밋 메시지 앞에 파트 이름을 붙입니다. 예: `engine: openat 주입 구현`

### 반드시 맞춰야 하는 인터페이스 (`svac.h`)

아래 항목이 다르면 합쳤을 때 컴파일이 안 되거나 잘못 동작합니다. 모두 `svac.h`에 정의하고, 이 헤더를 기준으로 개발합니다.

**1. 파트 간 함수**

```c
/* engine.c : 시나리오 1개 실행. sc == NULL이면 주입 없이 정상 실행 */
int engine_run(const char *workdir, char *const argv[],
               const scenario *sc, run_result *out);

/* explorer.c : 시나리오 목록 생성(반환: 개수), 전체 실행 */
int plan_scenarios(const char *trace_path, scenario **out_list);
typedef void (*run_done_fn)(int idx, const scenario *sc, const run_result *r);
int run_all(char *const argv[], scenario *list, int n,
            int max_jobs, int timeout_sec, run_result *results,
            run_done_fn on_done);   /* 하나 끝날 때마다 on_done 호출 (NULL 가능) */

/* verdict.c : 판정 */
verdict judge(const scenario *sc, const run_result *r,
              const char *origin_dir, const char *run_dir);
const char *verdict_name(verdict v);   /* "OK", ..., "Silent failure" */
int outputs_equal(const char *dir_a, const char *dir_b);  /* 같으면 1, 다르면 0, 오류 -1 */

/* util.c : 시스템 콜 번호 -> 이름 */
const char *sysname(int sysno);

/* ui.c : 화면 */
void ui_init(int use_curses);
void ui_update(int idx, const scenario *sc, verdict v);
void ui_finish(void);
```

**2. 구조체 · enum**

- `scenario`, `run_result`, `verdict`, `inj_type`의 필드 이름·순서·의미를 바꾸지 않습니다.
- enum은 숫자로 주고받으므로 **값의 순서를 바꾸지 않습니다.**

**3. 값의 의미**

| 항목 | 규칙 |
| --- | --- |
| 시스템 콜 표기 | 커널 번호(`SYS_openat`, `SYS_write` 등, `<sys/syscall.h>`). 화면 표시는 `sysname(int sysno)` 하나로 통일 |
| `nth` | **1부터** 셈 (1 = 첫 번째 호출) |
| errno 값 | **양수**로 저장 (`ENOSPC`). 음수 변환은 엔진이 함 |
| 부분 I/O의 `value` | 줄인 뒤의 **새 count** (예: 1) |
| `run_result.status` | `waitpid` 결과를 **그대로** 저장. 해석은 판정 파트가 함 |
| 함수 반환값 | 성공 0(또는 개수), 실패 -1 |
| 메모리 | `plan_scenarios`가 만든 목록은 부른 쪽(`main.c`)이 `free` |

**4. 파일 · 폴더 규칙**

```
svac-runs/
├── origin/     정상 실행 (판정 기준)
├── origin2/    정상 실행 2회차 (결정성 검사용, origin과 outputs_equal로 비교)
├── 0001/       시나리오 1번 (폴더 이름은 %04d)
└── ...
```

- 각 폴더 안 로그 파일 이름: `stdout.log`, `stderr.log`, `trace.log`
- `trace.log` 한 줄 형식: `seq sysno nth arg0 arg1 arg2 ret inj` (공백 구분, 10진수)
  - `nth`: 그 시스템 콜 종류의 몇 번째 호출인지 (1부터), `inj`: 이 호출에 주입했으면 1
  - 모든 시스템 콜을 기록하고, 횟수는 대상의 `execve`가 끝난 뒤부터 셉니다.
- tracer → 메인 pipe로는 `run_result` 구조체를 그대로 `write` / `read`
- **작업 폴더와 경로**
  - 엔진은 대상을 exec하기 전에 `chdir(workdir)` 합니다. 대상이 상대 경로로 만드는 출력 파일은 각 폴더 안에 생깁니다.
  - `main.c`는 argv 중 **실행 전에 이미 존재하는 파일**(대상 프로그램 경로, 입력 파일)을 절대 경로로 바꿔서 넘깁니다. 출력 파일 이름은 그대로 둡니다.
  - 그래서 출력 파일은 svac 실행 전에 현재 폴더에 없어야 합니다.
  - `outputs_equal`은 `stdout.log`와, 로그 3개를 뺀 폴더 안의 모든 파일을 비교합니다.
- **타임아웃:** `run_all`이 제한 시간을 넘긴 tracer를 `SIGKILL` 하고 `timed_out = 1`로 채웁니다. 엔진은 `PTRACE_O_EXITKILL`을 켜서 tracer가 죽으면 대상도 함께 죽게 합니다.

**5. 시나리오 생성 규칙**

| 시스템 콜 | 주입하는 실패 |
| --- | --- |
| `openat` | ENOENT |
| `read` | EIO, EINTR, 부분 I/O (count → 1) |
| `write` | ENOSPC, EIO, 부분 I/O (count → 1) |
| `close` | EIO |
| 시그널 | 첫 번째 `read`에 SIGINT, 첫 번째 `write`에 SIGPIPE |

- 정상 실행에 나온 위 시스템 콜의 모든 호출마다 해당 실패를 하나씩 만듭니다.
- 순서: `trace.log` 순서대로, 한 호출 안에서는 위 표에 적힌 순서. 시그널 시나리오는 그 호출(첫 번째 `read`/`write`)의 다른 시나리오 바로 뒤에 붙입니다.
- 시나리오가 `MAX_SCENARIOS`(1024)를 넘으면 앞에서부터 1024개만 씁니다.

**6. 상수 · 빌드**

```c
#define MAX_SCENARIOS 1024
#define PATH_LEN      256
#define RUN_ROOT      "svac-runs"
```

- 컴파일 옵션: `-Wall -Wextra -std=gnu11`, 경고 없이 빌드
- `svac.h`에는 중복 포함 방지(`#ifndef SVAC_H`)를 넣습니다.

### 코드 스타일 (권장)

- 이름은 `snake_case`, 함수 앞에 파트 접두어(`engine_`, `ui_` 등)
- 들여쓰기는 스페이스 4칸
