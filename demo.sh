#!/bin/bash
#
# demo.sh - 최신 코드 받기, 빌드, 데모 실행, 자동 검사를 한 번에 한다
#
# 사용법: (어느 폴더에서든) ~/26-sysprog-project/demo.sh [-y]
#   -y   단계 사이에 Enter를 기다리지 않고 끝까지 진행 (curses 단계는 건너뜀)
#
# 순서
#   1. git pull + make
#   2. mycp_bug   텍스트 리포트   (기대: Silent failure, exit 1)
#   3. mycp_fixed 텍스트 리포트   (기대: exit 0)
#   4. mycp_bug   curses 화면     (q로 종료)
#   5. targets/check.sh          (기대: PASS 4줄)
#
# 결과 폴더는 /tmp/svac-demo/ 아래에 남는다.

set -u

ROOT=$(cd "$(dirname "$0")" && pwd)
SVAC="$ROOT/svac"
T="$ROOT/targets"
INPUT="$T/sample.txt"
DEMO=/tmp/svac-demo

AUTO=0
if [ "${1:-}" = "-y" ]; then
    AUTO=1
elif [ $# -gt 0 ]; then
    echo "사용법: $0 [-y]" >&2
    exit 2
fi

title() {
    printf '\n\033[1;36m==== %s ====\033[0m\n' "$1"
}

pause() {
    if [ "$AUTO" -eq 0 ]; then
        printf '\n[Enter를 누르면 다음 단계로]'
        read -r _
    fi
}

# run_text 이름 기대종료코드 대상 [인자...] : 빈 폴더에서 svac --text 실행, 종료 코드 출력
run_text() {
    local name=$1 want=$2
    shift 2
    local dir="$DEMO/$name" got

    rm -rf "$dir"
    mkdir -p "$dir"
    (cd "$dir" && "$SVAC" --text "$@")
    got=$?
    echo
    echo "svac 종료 코드: $got (기대: $want)   결과 폴더: $dir/svac-runs"
}

# 1. 최신 코드 + 빌드
title "1. 최신 코드 받기 + 빌드"
if ! git -C "$ROOT" pull --ff-only; then
    echo "경고: git pull 실패. 지금 코드로 계속합니다."
fi
if ! make -C "$ROOT"; then
    echo "빌드 실패. 위 오류를 확인하세요." >&2
    exit 2
fi
pause

# 2. 버그 있는 버전
title "2. mycp_bug (write 반환값을 확인하지 않는 복사 프로그램)"
run_text mycp_bug 1 "$T/mycp_bug" "$INPUT" out.txt
pause

# 3. 고친 버전
title "3. mycp_fixed (반환값을 확인하도록 고친 버전)"
run_text mycp_fixed 0 "$T/mycp_fixed" "$INPUT" out.txt
pause

# 4. curses 화면 (터미널일 때만)
title "4. curses 화면 (끝나면 q로 종료)"
if [ "$AUTO" -eq 1 ] || [ ! -t 0 ] || [ ! -t 1 ]; then
    echo "건너뜀 (-y 모드이거나 터미널이 아님)"
else
    rm -rf "$DEMO/curses"
    mkdir -p "$DEMO/curses"
    (cd "$DEMO/curses" && "$SVAC" "$T/mycp_bug" "$INPUT" out.txt)
    echo "svac 종료 코드: $?"
    pause
fi

# 5. 자동 검사
title "5. 자동 검사 (targets/check.sh)"
"$T/check.sh"
rc=$?

echo
if [ "$rc" -eq 0 ]; then
    echo "데모 완료: 자동 검사 모두 통과"
else
    echo "데모 완료: 자동 검사에 FAIL이 있습니다"
fi
exit "$rc"
