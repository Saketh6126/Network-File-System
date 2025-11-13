# Simple Makefile for compiling the file system components

# Compiler and flags
CC = gcc
CFLAGS = -Wall -Wextra -g -std=c99

# Targets
all: name_server storage_server client

nm_server: nm.c
	$(CC) $(CFLAGS) -o name_server name_server.c -pthread

ss_server: ss.c
	$(CC) $(CFLAGS) -o storage_server storage_server.c

client: client.c
	$(CC) $(CFLAGS) -o client client.c

clean:
	rm -f name_server storage_server client