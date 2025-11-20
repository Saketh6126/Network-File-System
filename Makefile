# Simple Makefile for compiling the file system components

# Compiler and flags
CC = gcc
CFLAGS = -Wall -g -std=c99 -D_POSIX_C_SOURCE=200809L

# Targets
all: name_server storage_server client

name_server: name_server.c
	$(CC) $(CFLAGS) -o name_server name_server.c -lpthread

storage_server: storage_server.c
	$(CC) $(CFLAGS) -o storage_server storage_server.c -lpthread

client: client.c
	$(CC) $(CFLAGS) -o client client.c

clean_data:
	rm -f *.dat

clean:
	rm -f name_server storage_server client
	rm -f *.dat
	rm -rf ss_storage_*