CFLAGS_SLIM = -Wall -Wextra -Werror -pedantic -std=c99
slim: slim.c
	$(CC) slim.c -o slim $(CFLAGS_SLIM)

# same thing with the sanitizers on, UB stops the program instead of just printing a warning
SAN = -g -fsanitize=address,undefined -fno-sanitize-recover=undefined
slim-asan: slim.c
	$(CC) slim.c -o slim-asan $(CFLAGS_SLIM) $(SAN)

slim slim-asan: ../allocator/zalloc.c ../allocator/zalloc.h

# the example config, turned into C strings so the binary can write it out. removed once built
slimrc_default.h: slimrc.example
	sed 's/\\/\\\\/g; s/"/\\"/g; s/.*/"&",/' $< > $@
slim slim-asan: slimrc_default.h
.INTERMEDIATE: slimrc_default.h

clean:
	rm -f slim slim-asan slimrc_default.h

.PHONY: clean
