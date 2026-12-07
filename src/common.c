#include "minigo/common.h"

int g_error_count = 0;

void arena_init(Arena *arena, size_t chunk_size) {
    if (chunk_size < 4096) {
        chunk_size = 64 * 1024; /* 64 KB default */
    }
    arena->chunk_size = chunk_size;
    arena->first = NULL;
    arena->current = NULL;
}

static ArenaChunk *arena_alloc_chunk(size_t capacity) {
    ArenaChunk *chunk = (ArenaChunk *)malloc(sizeof(ArenaChunk) + capacity);
    if (!chunk) {
        fprintf(stderr, "Fatal error: Out of memory in Arena allocator!\n");
        exit(1);
    }
    chunk->next = NULL;
    chunk->capacity = capacity;
    chunk->used = 0;
    return chunk;
}

void *arena_alloc(Arena *arena, size_t size) {
    /* 8-byte alignment */
    size = (size + 7) & ~((size_t)7);

    if (!arena->current || arena->current->used + size > arena->current->capacity) {
        size_t next_cap = arena->chunk_size;
        if (size > next_cap) {
            next_cap = size;
        }
        ArenaChunk *new_chunk = arena_alloc_chunk(next_cap);
        if (!arena->first) {
            arena->first = new_chunk;
        } else {
            arena->current->next = new_chunk;
        }
        arena->current = new_chunk;
    }

    void *ptr = arena->current->data + arena->current->used;
    arena->current->used += size;
    return ptr;
}

char *arena_strndup(Arena *arena, const char *str, size_t len) {
    char *copy = (char *)arena_alloc(arena, len + 1);
    memcpy(copy, str, len);
    copy[len] = '\0';
    return copy;
}

char *arena_strdup(Arena *arena, const char *str) {
    return arena_strndup(arena, str, strlen(str));
}

void arena_free_all(Arena *arena) {
    ArenaChunk *curr = arena->first;
    while (curr) {
        ArenaChunk *next = curr->next;
        free(curr);
        curr = next;
    }
    arena->first = NULL;
    arena->current = NULL;
}

char *read_file_to_string(const char *path, size_t *out_length) {
    FILE *f = fopen(path, "rb");
    if (!f) {
        return NULL;
    }

    fseek(f, 0, SEEK_END);
    long sz = ftell(f);
    fseek(f, 0, SEEK_SET);

    if (sz < 0) {
        fclose(f);
        return NULL;
    }

    char *buf = (char *)malloc(sz + 1);
    if (!buf) {
        fclose(f);
        return NULL;
    }

    size_t read_bytes = fread(buf, 1, sz, f);
    buf[read_bytes] = '\0';
    fclose(f);

    if (out_length) {
        *out_length = read_bytes;
    }
    return buf;
}

/* Diagnostics can be buffered (during type checking) and printed sorted by position,
 * so that e.g. "declared and not used" errors appear where they belong. */
typedef struct {
    int line, col;
    char *text;
} Diag;

static Diag *g_diags = NULL;
static size_t g_diag_count = 0, g_diag_cap = 0;
static bool g_buffering = false;

void diag_begin_buffering(void) {
    g_buffering = true;
}

static int diag_cmp(const void *a, const void *b) {
    const Diag *x = (const Diag *)a, *y = (const Diag *)b;
    if (x->line != y->line) return x->line - y->line;
    return x->col - y->col;
}

void diag_flush(void) {
    qsort(g_diags, g_diag_count, sizeof(Diag), diag_cmp);
    for (size_t i = 0; i < g_diag_count; i++) {
        fputs(g_diags[i].text, stderr);
        free(g_diags[i].text);
    }
    free(g_diags);
    g_diags = NULL;
    g_diag_count = g_diag_cap = 0;
    g_buffering = false;
}

static void emit_diag(SourcePos pos, const char *kind, const char *fmt, va_list args) {
    char msg[1024];
    vsnprintf(msg, sizeof(msg), fmt, args);
    char line[1200];
    snprintf(line, sizeof(line), "%s:%d:%d: %s: %s\n", pos.filename ? pos.filename : "<input>", pos.line, pos.col,
             kind, msg);
    if (!g_buffering) {
        fputs(line, stderr);
        return;
    }
    if (g_diag_count == g_diag_cap) {
        g_diag_cap = g_diag_cap ? g_diag_cap * 2 : 16;
        g_diags = (Diag *)realloc(g_diags, g_diag_cap * sizeof(Diag));
        if (!g_diags) {
            fputs(line, stderr);
            return;
        }
    }
    size_t n = strlen(line);
    char *copy = (char *)malloc(n + 1);
    if (!copy) {
        fputs(line, stderr);
        return;
    }
    memcpy(copy, line, n + 1);
    g_diags[g_diag_count].line = pos.line;
    g_diags[g_diag_count].col = pos.col;
    g_diags[g_diag_count].text = copy;
    g_diag_count++;
}

void report_error(SourcePos pos, const char *fmt, ...) {
    g_error_count++;
    va_list args;
    va_start(args, fmt);
    emit_diag(pos, "error", fmt, args);
    va_end(args);
}

void report_warning(SourcePos pos, const char *fmt, ...) {
    va_list args;
    va_start(args, fmt);
    emit_diag(pos, "warning", fmt, args);
    va_end(args);
}
