#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <unistd.h>
#include <termios.h>
#include <errno.h>

struct termios og_raw;

void die(const char *s){ // error handler
	perror(s); // prints out the string + descriptive error caused by any function, from the global var errno
	exit(1); 
}

void disableRaw () { // restoring terminals og attr when program exits
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &og_raw) == -1) die("tcsetattr"); // TCSAFLUSH flushes any unread inputs 
}

void enableRawDawg() {	// turning off the canonical mode to render to user interface (typing ps after sudo works the same way)
	if (tcgetattr(STDIN_FILENO, &og_raw) == -1) die("tcgetattr"); // reading attributes by terminal 
	atexit(disableRaw);

	struct termios raw = og_raw;
	raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP); // IXON - input flag to turn off Ctrl-S (XOFF, transmission stop) and Ctrl-Q (XON, transmission resume). ICRNL - input carriage return new line. BRKINT - break condition (sends SIGINT signal). INPCK - parity check (doesnt apply to modern terminal emulators). ISTRIP - 8th bit of each input byte sets to 0.
	raw.c_oflag &= ~(OPOST); // OPOST - output post-processing of output, to disable the "\n" -> "\r\n" default (only) output processing feature
	raw.c_cflag |= (CS8); // CS8 - sets the char size to 8 bits per byte
	raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN); // modifying the local flag as ECHO - bitflag (__01000) so 4th bit becomes 0. ICANON - canonical mode flag(to read input byte-by-byte instead of line-by-line). ISIG - signal flag which we disabling, Ctrl-C (SIGINT) and Ctrl-Z (SIGTSTP) and to read it as bytes. IEXTEN to disable Ctrl-V 
	raw.c_cc[VMIN] = 0; // indexes into the c_cc field (control chars, an array of bytes controlling various terminal settings). VMIN = min no of bytes of input needed before read() can return (set to 0 so read() returns asap)
	raw.c_cc[VTIME] = 1; // max amount of time to wait before read() returns, 1/10 th of a second (1 = 100 ms)

	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) die("tcsetattr"); // writing the new terminal attributes back out
}

int main() {
	enableRawDawg(); // disabling the canonical mode -> raw mode
	
	while(1) {
	char c = '\0';
	if (read(STDIN_FILENO, &c, 1) == -1 && errno != EAGAIN) die("read"); // reading from the standard input (unistd.h) 1 byte, read () returns 0 if reached eof
	if (iscntrl(c)) printf("%d\r\n", c); // display keypresses, non printable char: ASCII 0-31, 127
	else printf("%d ('%c')\r\n", c, c); // '\r' carriage return explicit so nl doesnt keep shifting right
	if (c == 'q') break; // q to quit
}
	return 0;
}
