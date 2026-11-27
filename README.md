# Syscall Vaccine

> 시스템 콜 실패를 자동으로 주입해, 숨은 에러 처리 버그를 찾는 도구

ELEC462 시스템 프로그래밍 팀 프로젝트 · Team 16 (박성해, 배한결, 이민석)

> **개발 중입니다.** 아래 사용법은 목표로 하는 동작이며, 구현 진행에 따라 바뀔 수 있습니다.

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

> 테스트 대상은 실행할 때마다 결과가 같은(결정적인) 프로그램이어야 합니다.

## 폴더 구조

```
.
├── svac.h        공통 헤더 (구조체, 함수 선언)
├── main.c        옵션 처리, 전체 흐름
├── engine.c      ptrace 주입 엔진
├── regs.c        아키텍처별 레지스터 접근
├── explorer.c    시나리오 생성 · 동시 실행 · 타임아웃
├── verdict.c     결과 판정
├── ui.c          curses 화면 · 텍스트 리포트
├── targets/      테스트용 프로그램 (mycp_bug, mycp_fixed 등)
├── Makefile
└── README.md
```

## 팀 · 역할

| 이름 | 담당 |
| --- | --- |
| 박성해 | 시나리오 생성 · 실행 (`explorer.c`) |
| 배한결 | ptrace 주입 엔진 (`engine.c`, `regs.c`) |
| 이민석 | 판정 · 화면 (`verdict.c`, `ui.c`) |

## 협업 규칙

- `main`에는 직접 push하지 않고, 브랜치(`feat/engine`, `feat/explorer`, `feat/ui`)에서 작업한 뒤 Pull Request로 합칩니다.
- `svac.h`를 바꿀 때는 별도 PR로 올리고 팀원 모두 확인합니다.
