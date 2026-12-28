CFLAGS_SLIM = -Wall -Wextra -Werror -pedantic -std=c99
slim: slim.c
	$(CC) slim.c -o slim $(CFLAGS_SLIM)

# same thing with the sanitizers on, UB stops the program instead of just printing a warning
SAN = -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
slim-asan: slim.c
	$(CC) slim.c -o slim-asan $(CFLAGS_SLIM) $(SAN)

clean:
	rm -f slim slim-asan

.PHONY: clean
