# Simple POSIX storage server build
CC := gcc
CFLAGS := -Wall -Wextra -std=c11 -O2 -D_POSIX_C_SOURCE=200112L -I../common/include -Iinclude
LDFLAGS := -pthread

SRC := src/main.c \
       src/ss_net.c \
       src/ss_register.c \
       src/ss_control.c \
       src/ss_client.c \
       src/ss_locks.c \
       src/ss_text.c \
       src/ss_meta.c \
       src/ss_history.c \
       src/ss_ip.c \
       ../common/src/protocol_util.c \
       ../common/src/log_common.c

TARGET := storage_server

OBJS := $(SRC:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
