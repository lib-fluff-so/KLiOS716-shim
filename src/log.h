#ifndef IOS_KL7_LOG_H
#define IOS_KL7_LOG_H

void shim_logf(const char *fmt, ...);

/* 0 => keep writing ramoops but stop drawing text on the panel. */
extern int log_console_enabled;

#endif
