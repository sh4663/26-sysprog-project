/*
 * nondet.c - 실행할 때마다 출력이 달라지는 프로그램 (테스트 대상)
 *
 * 담당: 이민석
 *
 * 사용법: nondet
 *
 * pid와 현재 시각(나노초)을 출력하므로 두 번 실행하면 결과가 다르다.
 * svac가 정상 실행 2번(origin, origin2)을 비교해
 * "결과가 다릅니다" 경고를 내는지 확인하는 용도다.
 */
#include <stdio.h>
#include <time.h>
#include <unistd.h>

int main(void)
{
    struct timespec ts;

    clock_gettime(CLOCK_REALTIME, &ts);
    printf("pid %d, time %ld.%09ld\n", (int)getpid(),
           (long)ts.tv_sec, ts.tv_nsec);
    return 0;
}
