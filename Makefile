# Simple Makefile for compiling the file system components

# Compiler and flags
CC = gcc
CFLAGS = -Wall -Wextra -g -std=c99

# Targets
all: clean_data name_server storage_server client

name_server: name_server.c
	$(CC) $(CFLAGS) -o name_server name_server.c

storage_server: storage_server.c
	$(CC) $(CFLAGS) -o storage_server storage_server.c

client: client.c
	$(CC) $(CFLAGS) -o client client.c

clean_data:
	rm -f *.dat
	rm -rf ss_storage_*
	rm -rf .checkpoints

clean:
	rm -f name_server storage_server client
	rm -f *.dat
	rm -rf ss_storage_*
	rm -rf .checkpoints