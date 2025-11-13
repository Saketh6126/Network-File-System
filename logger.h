#ifndef LOGGER_H
#define LOGGER_H

#include <stdio.h>
#include <time.h>
#include <string.h>

// Simple log function
// level: "INFO", "ERROR", "DEBUG"
// message: The log message
static inline void log_message(const char* level, const char* message) {
    time_t now;
    time(&now);
    char *time_str = ctime(&now);
    time_str[strlen(time_str) - 1] = '\0'; // Remove newline from ctime

    printf("[%s] [%s] %s\n", time_str, level, message);
    fflush(stdout); // Ensure log is written immediately
}

#endif