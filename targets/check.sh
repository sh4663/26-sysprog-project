#!/bin/bash
#
# check.sh - 테스트 대상으로 svac를 돌려 종료 코드가 기대와 같은지 확인한다
#
# 담당: 이민석
#
# 사용법: (레포 최상위에서) make && targets/check.sh
#
# svac는 현재 폴더에 svac-runs/를 만들고, 출력 파일이 현재 폴더에 없어야 하므로
# 대상마다 빈 임시 폴더를 만들어 그 안에서 실행한다.

set -u

ROOT=$(cd "$(dirname "$0")/.." && pwd)
SVAC="$ROOT/svac"
T="$ROOT/targets"
INPUT="$T/sample.txt"

if [ ! -x "$SVAC" ]; then
    echo "svac가 없습니다. 먼저 make 하세요." >&2
    exit 2
fi

fail=0
TMP=$(mktemp -d)
trap 'rm -rf "$TMP"' EXIT

# check 이름 기대종료코드 대상 [인자...]
check() {
    local name=$1 want=$2
    shift 2
    local dir="$TMP/$name" got

    mkdir -p "$dir"
    (cd "$dir" && "$SVAC" --text "$@" >report.txt 2>stderr.txt)
    got=$?

    if [ "$got" -eq "$want" ]; then
        echo "PASS  $name (exit $got)"
    else
        echo "FAIL  $name: exit $got, 기대 $want"
        sed 's/^/      /' "$dir/stderr.txt" | tail -5
        fail=1
    fi
}

# svac 종료 코드: 0 = 버그 없음, 1 = Silent/Crash/Hang 발견, 2 = 오류
check mycp_bug    1 "$T/mycp_bug"    "$INPUT" out.txt
check mycp_fixed  0 "$T/mycp_fixed"  "$INPUT" out.txt
check mycat_crash 1 "$T/mycat_crash" "$INPUT"

# nondet: 결정성 경고가 나와야 한다 (종료 코드는 상관없음)
mkdir -p "$TMP/nondet"
(cd "$TMP/nondet" && "$SVAC" --text "$T/nondet" >/dev/null 2>stderr.txt)
if grep -q '결과가 다릅니다' "$TMP/nondet/stderr.txt"; then
    echo "PASS  nondet (결정성 경고)"
else
    echo "FAIL  nondet: 결정성 경고가 나오지 않음"
    fail=1
fi

exit $fail
