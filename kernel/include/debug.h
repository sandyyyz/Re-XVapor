#ifndef __DEBUG_H__
#define __DEBUG_H__

/* ANSI-colored log macros (the only ones with live callers). */
#define ASSERT(cond)                                                                     \
    do {                                                                                 \
        if (!(cond)) {                                                                   \
            printf("\33[1;31m[ASSERT][%s,%d,%s] ASSERT: \"" #cond "\" failed \t \33[0m", \
                   __FILE__, __LINE__, __func__);                                        \
            panic("assert failed");                                                      \
        }                                                                                \
    } while (0)

#define Log(format, ...)                                  \
    printf("\33[1;34m[LOG][%s,%d,%s] " format "\33[0m\n", \
           __FILE__, __LINE__, __func__, ##__VA_ARGS__)

#define Warn(format, ...)                                  \
    printf("\33[1;31m[WARN][%s,%d,%s] " format "\33[0m\n", \
           __FILE__, __LINE__, __func__, ##__VA_ARGS__)

#define Info(fmt, ...) printf("[INFO] " fmt "", ##__VA_ARGS__);

#endif // __DEBUG_H__
