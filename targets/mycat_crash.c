/*
 * mycat_crash.c - 파일 열기 실패를 확인하지 않아 죽는 cat (테스트 대상)
 *
 * 담당: 이민석
 *
 * 사용법: mycat_crash 파일
 *
 * 일부러 넣은 버그: fopen()이 NULL을 돌려줘도 그대로 fgets()에 넘긴다.
 * open이 실패하면 NULL 역참조로 SIGSEGV를 받고 죽는다.
 *
 * svac에서 기대하는 판정:
 *   openat ENOENT          -> Crash (SIGSEGV, 주입하지 않은 시그널)
 *   read   EIO / EINTR     -> Silent failure (fgets가 NULL을 돌려줘 EOF로 착각)
 *                             단, EOF를 받는 마지막 read는 OK
 *   write  ENOSPC / EIO    -> Silent failure (printf 결과를 확인하지 않음)
 */
#include <stdio.h>

int main(int argc, char *argv[])
{
    char line[256];
    FILE *fp;

    if (argc != 2) {
        fprintf(stderr, "사용법: %s 파일\n", argv[0]);
        return 2;
    }

    fp = fopen(argv[1], "r");       /* 버그: NULL 확인 없음 */
    while (fgets(line, sizeof(line), fp) != NULL)
        printf("%s", line);

    fclose(fp);
    return 0;
}
