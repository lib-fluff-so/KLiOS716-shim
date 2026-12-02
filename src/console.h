#ifndef IOS_KL7_CONSOLE_H
#define IOS_KL7_CONSOLE_H

void console_init(void);
void console_write(const char *text, unsigned long length);
void console_bar(unsigned int step, unsigned int color);

#endif
