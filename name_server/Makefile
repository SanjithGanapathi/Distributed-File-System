# Makefile for nameserver
CC = gcc
CFLAGS = -Wall  -I../common/include -Iinclude
LDFLAGS = -pthread

SRCDIR = src
SOURCES = $(SRCDIR)/nm_main.c \
           $(SRCDIR)/nm_network.c \
           $(SRCDIR)/nm_client.c \
           $(SRCDIR)/nm_storage.c \
           $(SRCDIR)/nm_utils.c \
           $(SRCDIR)/nm_helpers.c \
           $(SRCDIR)/nm_info.c \
           $(SRCDIR)/hashtable.c
TARGET = nm_server

.PHONY: all clean

all: $(TARGET)

$(TARGET): $(SOURCES)
	$(CC) $(CFLAGS) -o $(TARGET) $(SOURCES) $(LDFLAGS)

clean:
	rm -f $(TARGET) $(SRCDIR)/*.o