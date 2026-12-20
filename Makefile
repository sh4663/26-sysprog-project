# Syscall Vaccine Makefile
#
#   make          svac + 테스트 대상(targets/) 빌드
#   make svac     svac만 빌드 (7개 파트 파일이 모두 있어야 함)
#   make objs     지금 있는 .c 파일만 컴파일 (다른 파트가 아직 없을 때 확인용)
#   make targets  targets/*.c 를 -static 으로 빌드
#   make check    빌드 후 테스트 대상으로 svac 종료 코드 자동 검사 (tests/check.c)
#   make clean    빌드 결과와 svac-runs/ 삭제

CC      := gcc
CFLAGS  := -Wall -Wextra -std=gnu11 -g
LDLIBS  := -lncurses

PARTS   := main engine regs explorer verdict ui util
OBJS    := $(PARTS:%=%.o)

TARGET_SRCS := $(wildcard targets/*.c)
TARGET_BINS := $(TARGET_SRCS:.c=)

CHECK_BIN := tests/check

.PHONY: all objs targets check clean

all: svac targets

svac: $(OBJS)
	$(CC) $(CFLAGS) -o $@ $^ $(LDLIBS)

%.o: %.c svac.h
	$(CC) $(CFLAGS) -c -o $@ $<

objs: $(patsubst %.c,%.o,$(wildcard *.c))

targets: $(TARGET_BINS)

# 동적 링크 로더가 여는 파일까지 시나리오에 섞이지 않도록 -static 으로 빌드
targets/%: targets/%.c
	$(CC) -Wall -Wextra -std=gnu11 -static -o $@ $<

$(CHECK_BIN): tests/check.c
	$(CC) $(CFLAGS) -o $@ $<

check: svac targets $(CHECK_BIN)
	./$(CHECK_BIN)

clean:
	rm -f $(OBJS) svac $(TARGET_BINS) $(CHECK_BIN)
	rm -rf svac-runs
