#ifndef MINIGO_COMMON_H
#define MINIGO_COMMON_H

#include <stdio.h>
#include <stdlib.h>
#include <stdint.h>
#include <stdbool.h>
#include <stddef.h>
#include <string.h>
#include <stdarg.h>

typedef struct {
    const char *filename;
    int line;
    int col;
} SourcePos;

/* Arena allocator: AST nodes, types and symbols are freed all at once at the end. */
typedef struct ArenaChunk {
    struct ArenaChunk *next;
    size_t capacity;
    size_t used;
    char data[1];
} ArenaChunk;

typedef struct {
    ArenaChunk *first;
    ArenaChunk *current;
    size_t chunk_size;
} Arena;

void arena_init(Arena *arena, size_t chunk_size);
void *arena_alloc(Arena *arena, size_t size);
char *arena_strndup(Arena *arena, const char *str, size_t len);
char *arena_strdup(Arena *arena, const char *str);
void arena_free_all(Arena *arena);

char *read_file_to_string(const char *path, size_t *out_length);

/* Error reporting */
void report_error(SourcePos pos, const char *fmt, ...);
extern int g_error_count;

/* Buffer diagnostics and print them sorted by source position on diag_flush(). */
void diag_begin_buffering(void);
void diag_flush(void);

#endif /* MINIGO_COMMON_H */
