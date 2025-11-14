# Simple POSIX client build
CC := gcc
CFLAGS := -Wall -Wextra -std=c11 -O2 -D_POSIX_C_SOURCE=200112L -I../common/include -Iinclude
LDFLAGS := 

SRC := src/main.c \
       src/client_net.c \
       src/client_parser.c \
       src/client_handlers.c \
       src/client_context.c \
       src/client_log.c \
       src/client_nm.c

TARGET := client

OBJS := $(SRC:.c=.o)

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(OBJS)
	$(CC) $(CFLAGS) -o $@ $(OBJS) $(LDFLAGS)

%.o: %.c
	$(CC) $(CFLAGS) -c $< -o $@

clean:
	rm -f $(OBJS) $(TARGET)
