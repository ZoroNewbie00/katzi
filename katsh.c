#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <sys/wait.h>

#define KSH_RL_BUFSIZE 1024
#define KSH_TOK_BUFSIZE 64
#define KSH_TOK_DELIM " \t\n\r\a"

int ksh_launch(char **args) {
	int status;
	pid_t pid, wpid;
	
	pid = fork();
	if (pid == 0) {
		if(execvp(args[0], args) == -1) perror("ksh");
		exit(EXIT_FAILURE);
	} else if (pid < 0) perror("ksh");
	else {
		do {
			wpid = waitpid(pid, &status, WUNTRACED);
		} while (!WIFEXITED(status) && !WIFSIGNALED(status));
	}
	
	return 1;	
}

char *ksh_read_line() {
	int bufsz = KSH_RL_BUFSIZE;
	int pos = 0, c;
	char *buf = malloc(sizeof(char) * bufsz);

	if (!buf) {
		fprintf(stderr, "ksh: allocation error\n");
		exit(EXIT_FAILURE);
	}

	while (1) {
		c = getchar();
		
		if (c == EOF || c == '\n') {
			buf[pos] = '\0';
			return buf;
		} else buf[pos] = c;
		pos++;

		if (pos >= bufsz) {
			bufsz *= 2;
			buf = realloc(buf, bufsz);
			
			if (!buf) {
     	  			fprintf(stderr, "ksh: allocation error\n");
   		     		exit(EXIT_FAILURE);
   	   		}
		}
	}
}

char **ksh_split_line(char *line) {
	int bufsz = KSH_TOK_BUFSIZE, pos = 0;
	char *token, **tokens = malloc(sizeof(char*) * bufsz);
	
	if (!tokens) {
		fprintf(stderr, "ksh: allocation error\n");
		exit(EXIT_FAILURE);
	}

	token = strtok(line, KSH_TOK_DELIM);
	while (token != NULL) {
		tokens[pos] = token;
		pos++;
	
		if (pos >= bufsz) {
			bufsz *= 2;
			tokens = realloc(tokens, sizeof(char*) * bufsz);
			if (!tokens) {
				fprintf(stderr, "ksh: allocation error\n");
				exit(EXIT_FAILURE);
			}
		}
				
		token = strtok(NULL, KSH_TOK_DELIM);
	} 	
	tokens[pos] = NULL;
	return tokens;
}	

int ksh_cd(char **args);
int ksh_help(char **args);
int ksh_exit(char **args);

char *builtin_str[] = {
	"cd",
	"help",
 	"exit"
};

int (*builtin_func[]) (char **) = {
	&ksh_cd,
	&ksh_help,
	&ksh_exit
};

int ksh_num_builtins() {
  return sizeof(builtin_str) / sizeof(char *);
}

int ksh_cd(char **args) {
	if (args[1] == NULL) fprintf(stderr, "ksh: expected argument to \"cd\"\n");
        else {
		if (chdir(args[1]) != 0) perror("ksh");
	}
	return 1;
}

int ksh_help(char **args) {
	int i;
	printf("ZoroNewbie's ksh\n");
	printf("Work in progress shell.\n");
	printf("Builtin Commands: \n");

	for (i = 0; i < ksh_num_builtins(); i++) {
		printf("  %s\n", builtin_str[i]);
  	}

	printf("Use the man command for information on other programs.\n");
	return 1;
}

int ksh_exit(char **args) {
	return 0;
}

int ksh_execute(char **args) {
	int i;

	if (args[0] == NULL) return 1;

	for (i = 0; i < ksh_num_builtins(); i++) {
		if (strcmp(args[0], builtin_str[i]) == 0) 
			return (*builtin_func[i])(args); 
	}

  return ksh_launch(args);
}

void ksh_loop(){
	char *line, **args;
	int status;

	do {
		printf("~ ");
		line = ksh_read_line();
		args = ksh_split_line(line);
		status = ksh_execute(args);

	free(line);
	free(args);
	} while (status);
}

int main(int argc, char **argv){

	ksh_loop();
	
	return EXIT_SUCCESS;
}
