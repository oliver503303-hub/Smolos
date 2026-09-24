#ifndef _STDIO_H
#define _STDIO_H
#include <stddef.h>
#include <stdarg.h>
typedef struct _FILE FILE;
extern FILE *stdin, *stdout, *stderr;
#define EOF (-1)
#define BUFSIZ 4096
#define SEEK_SET 0
#define SEEK_CUR 1
#define SEEK_END 2
int   printf(const char *fmt, ...);
int   fprintf(FILE *f, const char *fmt, ...);
int   sprintf(char *out, const char *fmt, ...);
int   snprintf(char *out, size_t cap, const char *fmt, ...);
int   vprintf(const char *fmt, va_list ap);
int   vfprintf(FILE *f, const char *fmt, va_list ap);
int   vsnprintf(char *out, size_t cap, const char *fmt, va_list ap);
int   vsprintf(char *out, const char *fmt, va_list ap);
int   puts(const char *s);
int   fputs(const char *s, FILE *f);
int   putchar(int c);
int   fputc(int c, FILE *f);
int   putc(int c, FILE *f);
int   getchar(void);
int   fgetc(FILE *f);
int   getc(FILE *f);
int   ungetc(int c, FILE *f);
char *fgets(char *buf, int cap, FILE *f);
FILE *fopen(const char *name, const char *mode);
FILE *fdopen(int fd, const char *mode);
int   fileno(FILE *f);
int   rename(const char *from, const char *to);
int   fclose(FILE *f);
size_t fread(void *buf, size_t size, size_t n, FILE *f);
size_t fwrite(const void *buf, size_t size, size_t n, FILE *f);
int   fflush(FILE *f);
int   fseek(FILE *f, long off, int whence);
long  ftell(FILE *f);
void  rewind(FILE *f);
int   feof(FILE *f);
int   ferror(FILE *f);
void  clearerr(FILE *f);
int   remove(const char *name);
void  perror(const char *s);
int   sscanf(const char *s, const char *fmt, ...);
int   scanf(const char *fmt, ...);
#endif
