CC ?= cc
CFLAGS ?= -std=c11 -O2 -Wall -Wextra
all: casino_server casino_client
casino_server: server.c
	$(CC) $(CFLAGS) $< -o $@
casino_client: client.c
	$(CC) $(CFLAGS) $< -o $@
clean:
	rm -f casino_server casino_client
