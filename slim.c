/*** includes ***/
#include <stdio.h>
#include <stdlib.h>
#include <ctype.h>
#include <unistd.h>
#include <sys/ioctl.h>
#include <termios.h>
#include <errno.h>

/*** defines ***/
#define CTRL_KEY(k) ((k) & 0x1f) // strips upper 3 bits of char to 0 (emulating what Ctrl + wtv does)

/*** data ***/
struct editorConfig { // global struct to contain editors' state
	int screenrows, screencols;
	struct termios og_raw;
} E;

/*** terminal ***/
void die(const char *s); // forward declaration

void disableRaw() { // restoring terminals og attr when program exits
	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &E.og_raw) == -1) die("tcsetattr"); // TCSAFLUSH flushes any unread inputs 
}

void die(const char *s){ // error handler
	write(STDOUT_FILENO, "\x1b[2J", 4); // for not letting the error to be printed wherever the cursor happens to be at that point & to prevent garbage left over on the screen
        write(STDOUT_FILENO, "\x1b[H", 3); // atexit() would cause the err msg by die() to be erased after printing it
	disableRaw(); // restore OPOST before perror() prints
	perror(s); // prints out the string + descriptive error caused by any function, from the global var errno
	exit(1); 
}

void enableRawDawg() {	// turning off the canonical mode to render to user interface (typing ps after sudo works the same way)
	if (tcgetattr(STDIN_FILENO, &E.og_raw) == -1) die("tcgetattr"); // reading attributes by terminal 
	atexit(disableRaw);

	struct termios raw = E.og_raw;
	raw.c_iflag &= ~(IXON | ICRNL | BRKINT | INPCK | ISTRIP); // IXON - input flag to turn off Ctrl-S (XOFF, transmission stop) and Ctrl-Q (XON, transmission resume). ICRNL - input carriage return new line. BRKINT - break condition (sends SIGINT signal). INPCK - parity check (doesnt apply to modern terminal emulators). ISTRIP - 8th bit of each input byte sets to 0.
	raw.c_oflag &= ~(OPOST); // OPOST - output post-processing of output, to disable the "\n" -> "\r\n" default (only) output processing feature
	raw.c_cflag |= (CS8); // CS8 - sets the char size to 8 bits per byte
	raw.c_lflag &= ~(ECHO | ICANON | ISIG | IEXTEN); // modifying the local flag as ECHO - bitflag (__01000) so 4th bit becomes 0. ICANON - canonical mode flag(to read input byte-by-byte instead of line-by-line). ISIG - signal flag which we disabling, Ctrl-C (SIGINT) and Ctrl-Z (SIGTSTP) and to read it as bytes. IEXTEN to disable Ctrl-V 
	raw.c_cc[VMIN] = 0; // indexes into the c_cc field (control chars, an array of bytes controlling various terminal settings). VMIN = min no of bytes of input needed before read() can return (set to 0 so read() returns asap)
	raw.c_cc[VTIME] = 1; // max amount of time to wait before read() returns, 1/10 th of a second (1 = 100 ms)

	if (tcsetattr(STDIN_FILENO, TCSAFLUSH, &raw) == -1) die("tcsetattr"); // writing the new terminal attributes back out
}

char editorReadKey() { // low-level keypress read
	int nread;
	char c;
	while ((nread = read(STDIN_FILENO, &c, 1)) != 1) {
		if(nread == -1 && errno != EAGAIN) die("read");
	}
	return c;
}

int getCursorPosition(int *rows, int *cols) { // n - device status report, can use to query terminal for status information, arg 6 to ask for the cursor position, then reading the reply from the standard input: 27[24:80R - esc seq Cursor Position Report

	(void)rows;
	(void)cols;
	if (write(STDOUT_FILENO, "\x1b[6n", 4) != 4) return -1;

	printf("\r\n");
	char c;
	while (read(STDIN_FILENO, &c, 1) == 1) {
		if (iscntrl(c)) printf("%d\r\n",c);
		else printf("%d ('%c')\r\n", c, c);
	}

	editorReadKey();
	return -1;
}



int getWindowSize(int *rows, int *cols) {
	struct winsize ws; // on ioctl() success, we get the col width and row high val in this struct

	if (1 || ioctl(STDOUT_FILENO, TIOCGWINSZ, &ws) == -1 || ws.ws_col == 0) { // TIOCGWINSZ = Terminal IOCtl(Input/Output Control) Get WINdow SiZe).
		if (write(STDOUT_FILENO, "\x1b[999C\x1b[999B", 12) != 12) return -1; // fallback strategy as ioctl() cant req win size on all systems. C - cursor forward, B - cursor down, 2 esc sequences are sent one after the other, they cant go past the edge of the screen hence a big no (999)
		return getCursorPosition(rows, cols);
	}
		else {
		*cols = ws.ws_col; // passing/returning multiple val back by int references from a function
		*rows = ws.ws_row;
		return 0;
	}
}

/*** input ***/	
void editorProcessKeypress() { // mapping keypresses to editor operations
	char c = editorReadKey();
	
	switch (c) {
		case CTRL_KEY('q'):
			write(STDOUT_FILENO, "\x1b[2J", 4);
     			write(STDOUT_FILENO, "\x1b[H", 3);
			exit(0);
			break;
	}
}

/*** output ***/
void editorDrawRows() { // drawing a column of tildes like vim
	int row;
	for (row = 0; row < E.screenrows; row++) {
		write(STDOUT_FILENO, "~\r\n", 3);
	}
}	

void editorRefreshScreen() { // clearing the screen
	write(STDOUT_FILENO, "\x1b[2J", 4); // writing 4 bytes out to the terminal. 1st: \x1b - escape char or 27 in decimal. other 3: [2J - J: erase in display to clear the screen, args comes before the command - 2: means clearing the entire screen. <esc>[1J clears the screen up to where the cursor is, and <esc>[0J clears the screen from the cursor up to the end of the screen (0 is default - <esc>[J).
	write(STDOUT_FILENO, "\x1b[H", 3); // repositioning to top-left corner to draw the editor interface. H - cursor position, 2 arg: row no & col no(centre for 80x24 will be <esc>[12;40H).
	
	editorDrawRows();

	write(STDOUT_FILENO, "\x1b[H", 3);
}

/*** init ***/
/* int main() {
	enableRawDawg(); // disabling the canonical mode -> raw mode
	
	while(1) {
	char c = '\0';
	if (read(STDIN_FILENO, &c, 1) == -1 && errno != EAGAIN) die("read"); // reading from the standard input (unistd.h) 1 byte, read () returns 0 if reached eof
	if (iscntrl(c)) printf("%d\r\n", c); // display keypresses, non printable char: ASCII 0-31, 127
	else printf("%d ('%c')\r\n", c, c); // '\r' carriage return explicit so nl doesnt keep shifting right
	if (c == CNTRL_KEY('q')) break; // q to quit
}
	return 0;
} stopped printing keypresses */

void initEditor() { // initializing all fields in E struct
	if (getWindowSize(&E.screenrows, &E.screencols) == -1) die("getWindowSize");
} 

int main() {
	enableRawDawg();
	initEditor();

	while (1) {
		editorRefreshScreen();
		editorProcessKeypress();
	}

	return 0;
}
