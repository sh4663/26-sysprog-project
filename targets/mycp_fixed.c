/*
 * mycp_fixed.c - 에러 처리를 제대로 한 복사 프로그램 (테스트 대상)
 *
 * 담당: 이민석
 *
 * 사용법: mycp_fixed 원본 사본
 *
 * mycp_bug.c와 같은 일을 하지만 모든 시스템 콜 실패를 처리한다.
 *   - read/write가 EINTR로 실패하면 다시 시도한다
 *   - 부분 쓰기는 남은 바이트를 마저 쓴다
 *   - 그 밖의 실패는 메시지를 남기고 exit 1
 *   - 사본의 close() 실패도 확인한다 (지연된 쓰기 에러가 여기서 보고될 수 있음)
 *
 * svac에서 기대하는 판정: Silent failure / Crash / Hang이 하나도 없어야 한다.
 *   openat ENOENT          -> Handled
 *   read   EIO             -> Handled
 *   read   EINTR / 부분 I/O -> OK
 *   write  ENOSPC / EIO    -> Handled
 *   write  부분 I/O        -> OK
 *   close  EIO             -> 원본: OK (읽기 전용이라 무시), 사본: Handled
 *   SIGINT / SIGPIPE       -> Expected
 */
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <unistd.h>

#define BUFSIZE 64

/* buf 전체를 쓴다. 부분 쓰기와 EINTR을 처리한다. 성공 0, 실패 -1 */
static int write_all(int fd, const char *buf, size_t len)
{
    while (len > 0) {
        ssize_t w = write(fd, buf, len);

        if (w < 0) {
            if (errno == EINTR)
                continue;
            return -1;
        }
        buf += w;
        len -= (size_t)w;
    }
    return 0;
}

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
        close(in);
        return 1;
    }

    for (;;) {
        n = read(in, buf, BUFSIZE);
        if (n == 0)
            break;                  /* EOF */
        if (n < 0) {
            if (errno == EINTR)
                continue;
            perror(argv[1]);
            goto fail;
        }
        if (write_all(out, buf, (size_t)n) != 0) {
            perror(argv[2]);
            goto fail;
        }
    }

    /* 원본은 읽기만 했으므로 close 실패는 결과에 영향이 없다 */
    close(in);
    if (close(out) != 0) {
        perror(argv[2]);
        return 1;
    }
    return 0;

fail:
    close(in);
    close(out);
    return 1;
}
