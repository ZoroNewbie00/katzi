slim: slim.c
	$(CC) slim.c -o slim -Wall -Wextra -Werror -pedantic -std=c99
katsh: katsh.c
	$(CC) katsh.c -o katsh -Wall -Wextra -Werror -pedantic -std=c99
clean: 
	rm -f slim katsh

.PHONY: clean
