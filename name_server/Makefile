# Makefile for nameserver
CC = gcc
# Add both relative and explicit include paths for clarity
CFLAGS = -Wall -I./include -Iinclude -I../common/include
LDFLAGS = -pthread

SRCDIR = src
SOURCES = $(SRCDIR)/nm_main.c \
           $(SRCDIR)/nm_network.c \
           $(SRCDIR)/nm_client.c \
           $(SRCDIR)/nm_storage.c \
           $(SRCDIR)/nm_utils.c \
           $(SRCDIR)/nm_helpers.c \
           $(SRCDIR)/nm_log.c \
           $(SRCDIR)/nm_info.c \
           $(SRCDIR)/nm_view.c \
           $(SRCDIR)/nm_users.c \
           $(SRCDIR)/nm_cache.c \
           $(SRCDIR)/nm_heartbeat.c \
           $(SRCDIR)/hashtable.c \
           ../common/src/net_common.c
HEADERS = $(wildcard include/*.h) $(wildcard ../common/include/*.h)
TARGET = nm_server

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SOURCES) $(HEADERS)
	$(CC) $(CFLAGS) -o $(TARGET) $(SOURCES) $(LDFLAGS)

clean:
	rm -f $(TARGET) $(SRCDIR)/*.o