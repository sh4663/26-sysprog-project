/*
 * mycp_bug.c - 에러 처리 버그가 있는 복사 프로그램 (테스트 대상)
 *
 * 담당: 이민석
 *
 * 사용법: mycp_bug 원본 사본
 *
 * 일부러 넣은 버그:
 *   - write() 반환값을 확인하지 않는다 (실패, 부분 쓰기 모두 무시)
 *   - read()가 -1을 돌려주면 EOF처럼 루프를 빠져나간다 (EINTR 재시도 없음)
 *   - close() 반환값을 확인하지 않는다
 * 그래도 항상 exit 0으로 성공을 보고한다.
 *
 * svac에서 기대하는 판정:
 *   openat ENOENT          -> Handled  (open 실패는 확인함)
 *   read   EIO / EINTR     -> Silent failure (사본이 잘림)
 *                             단, EOF를 받는 마지막 read는 OK (잃는 데이터 없음)
 *   read   부분 I/O        -> OK
 *   write  ENOSPC / EIO    -> Silent failure
 *   write  부분 I/O        -> Silent failure (나머지 바이트를 버림)
 *   close  EIO             -> OK
 *   SIGINT / SIGPIPE       -> Expected
 */
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

/* 작게 잡아서 read/write가 여러 번 불리게 한다 (시나리오가 여러 개 생김) */
#define BUFSIZE 64

int main(int argc, char *argv[])
{
    char buf[BUFSIZE];
    ssize_t n;
    int in, out;

    if (argc != 3) {
        fprintf(stderr, "사용법: %s 원본 사본\n", argv[0]);
        return 2;
    }

    in = open(argv[1], O_RDONLY);
    if (in < 0) {
        perror(argv[1]);
        return 1;
    }
    out = open(argv[2], O_WRONLY | O_CREAT | O_TRUNC, 0644);
    if (out < 0) {
        perror(argv[2]);
        return 1;
    }

    while ((n = read(in, buf, BUFSIZE)) > 0)
        write(out, buf, n);   /* 버그: 반환값을 확인하지 않음 */

    close(in);
    close(out);
    return 0;
}
