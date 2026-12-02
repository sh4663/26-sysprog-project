/*
 * regs.h - 아키텍처별 레지스터 접근 (engine.c 내부용, 담당: 주입 엔진)
 *
 * svac.h에 넣지 않고 engine.c / regs.c 만 쓴다.
 * x86_64, arm64(aarch64)를 지원한다.
 */
#ifndef REGS_H
#define REGS_H

#include <sys/types.h>
#include <sys/user.h>

typedef struct {
    struct user_regs_struct r;   /* PTRACE_GETREGSET(NT_PRSTATUS)로 읽은 값 */
} regs_t;

/* 대상의 레지스터를 읽는다 / 쓴다. 성공 0, 실패 -1 */
int  regs_read(pid_t pid, regs_t *regs);
int  regs_write(pid_t pid, const regs_t *regs);

/* 시스템 콜 진입 멈춤에서만 의미 있음 */
long regs_sysno(const regs_t *regs);
long regs_arg(const regs_t *regs, int i);          /* i = 0, 1, 2 */
void regs_set_arg(regs_t *regs, int i, long v);    /* 바꾼 뒤 regs_write 필요 */

/* 시스템 콜 번호를 바꾼다 (진입 멈춤에서). -1이면 커널이 실행하지 않는다.
 * x86_64는 regs를 바꾼 뒤 regs_write가 필요하고, arm64는 바로 반영된다.
 * 성공 0, 실패 -1 */
int  regs_set_sysno(pid_t pid, regs_t *regs, long sysno);

/* 시스템 콜 종료 멈춤에서만 의미 있음 */
long regs_ret(const regs_t *regs);
void regs_set_ret(regs_t *regs, long v);           /* 바꾼 뒤 regs_write 필요 */

#endif /* REGS_H */
