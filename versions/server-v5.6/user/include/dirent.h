#ifndef _DIRENT_H
#define _DIRENT_H
#include <stddef.h>
#define DT_UNKNOWN 0
#define DT_DIR     4
#define DT_REG     8
struct dirent {
    unsigned char d_type;
    unsigned long d_size;          // SmolOS extra: file size
    unsigned long d_mtime;         // SmolOS extra: unix seconds
    char          d_name[256];
};
typedef struct _DIR DIR;
DIR           *opendir(const char *path);
struct dirent *readdir(DIR *d);
int            closedir(DIR *d);
void           rewinddir(DIR *d);
#endif
