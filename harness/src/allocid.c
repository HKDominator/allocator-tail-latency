#define _GNU_SOURCE
#include "atl/allocid.h"

#include "atl/procstat.h"

#include <dlfcn.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>

const char *atl_allocator_kind_name(atl_allocator_kind kind)
{
    switch (kind) {
    case ATL_ALLOC_GLIBC:    return "glibc";
    case ATL_ALLOC_JEMALLOC: return "jemalloc";
    case ATL_ALLOC_TCMALLOC: return "tcmalloc";
    case ATL_ALLOC_MIMALLOC: return "mimalloc";
    default:                 return "unknown";
    }
}

bool atl_allocator_kind_parse(const char *name, atl_allocator_kind *out)
{
    if (!name)
        return false;
    if (strcmp(name, "glibc") == 0)    { *out = ATL_ALLOC_GLIBC;    return true; }
    if (strcmp(name, "jemalloc") == 0) { *out = ATL_ALLOC_JEMALLOC; return true; }
    if (strcmp(name, "tcmalloc") == 0) { *out = ATL_ALLOC_TCMALLOC; return true; }
    if (strcmp(name, "mimalloc") == 0) { *out = ATL_ALLOC_MIMALLOC; return true; }
    return false;
}

bool atl_allocid_find_mapping(const char *maps_text, const char *needle,
                              char *out, size_t out_len)
{
    if (!maps_text || !needle || out_len == 0)
        return false;
    out[0] = '\0';

    const char *line = maps_text;
    while (*line) {
        const char *eol = strchr(line, '\n');
        size_t line_len = eol ? (size_t)(eol - line) : strlen(line);

        /* The path is the last field; it starts at the first '/' after the
         * five fixed columns. Matching on the whole line would let the needle
         * hit an address or an inode number. */
        const char *path = memchr(line, '/', line_len);
        if (path) {
            size_t path_len = line_len - (size_t)(path - line);
            /* memmem rather than strstr: the line is not NUL terminated here. */
            if (memmem(path, path_len, needle, strlen(needle)) != NULL) {
                size_t copy = (path_len < out_len - 1) ? path_len : out_len - 1;
                memcpy(out, path, copy);
                out[copy] = '\0';
                return true;
            }
        }

        if (!eol)
            break;
        line = eol + 1;
    }
    return false;
}

static void find_library(const char *needle, char *out, size_t out_len)
{
    out[0] = '\0';
    /* /proc/self/maps can be large on a process with many mappings; 256 kB
     * covers anything this harness produces. A truncated read would only cost
     * the library path, which is informational. */
    static char buf[262144];
    if (atl_read_file("/proc/self/maps", buf, sizeof(buf)) < 0)
        return;
    atl_allocid_find_mapping(buf, needle, out, out_len);
}

/* Each allocator exports something the others do not. Probing the symbol is
 * more reliable than looking at LD_PRELOAD, because it answers the question
 * that actually matters: which implementation will this process's malloc call
 * reach. */
static void *probe(const char *symbol)
{
    return dlsym(RTLD_DEFAULT, symbol);
}

void atl_allocid_detect(atl_allocator_id *out)
{
    memset(out, 0, sizeof(*out));
    out->kind = ATL_ALLOC_UNKNOWN;
    snprintf(out->name, sizeof(out->name), "unknown");
    snprintf(out->version, sizeof(out->version), "unknown");

    /* ---- mimalloc ---------------------------------------------------- */
    int (*mi_version)(void) = (int (*)(void))probe("mi_version");
    if (mi_version) {
        out->kind = ATL_ALLOC_MIMALLOC;
        snprintf(out->name, sizeof(out->name), "mimalloc");
        int v = mi_version();
        /* mi_version returns the version as a packed decimal, e.g. 212 for
         * 2.1.2. */
        snprintf(out->version, sizeof(out->version), "%d.%d.%d",
                 v / 100, (v / 10) % 10, v % 10);
        out->version_known = true;
        find_library("mimalloc", out->library_path, sizeof(out->library_path));
        return;
    }

    /* ---- jemalloc ---------------------------------------------------- */
    int (*je_mallctl)(const char *, void *, size_t *, void *, size_t) =
        (int (*)(const char *, void *, size_t *, void *, size_t))probe("mallctl");
    if (je_mallctl) {
        out->kind = ATL_ALLOC_JEMALLOC;
        snprintf(out->name, sizeof(out->name), "jemalloc");
        const char *version = NULL;
        size_t len = sizeof(version);
        if (je_mallctl("version", &version, &len, NULL, 0) == 0 && version) {
            snprintf(out->version, sizeof(out->version), "%s", version);
            out->version_known = true;
        }
        find_library("jemalloc", out->library_path, sizeof(out->library_path));
        return;
    }

    /* ---- tcmalloc ----------------------------------------------------- */
    /* gperftools exports tc_malloc; the newer standalone TCMalloc exports
     * TCMalloc_Internal symbols. Either identifies it. */
    if (probe("tc_malloc") || probe("TCMallocInternalMalloc")) {
        out->kind = ATL_ALLOC_TCMALLOC;
        snprintf(out->name, sizeof(out->name), "tcmalloc");

        /* gperftools has no version call. The library path carries the
         * soname, which is the best available answer, so the version is
         * recorded as derived rather than reported. */
        find_library("tcmalloc", out->library_path, sizeof(out->library_path));
        if (out->library_path[0]) {
            const char *base = strrchr(out->library_path, '/');
            /* Bounded explicitly: the path can be far longer than the
             * version field, and a silent truncation in the middle of a
             * soname would make two different builds look identical in the
             * record. */
            snprintf(out->version, sizeof(out->version), "from soname %.100s",
                     base ? base + 1 : out->library_path);
        }
        return;
    }

    /* ---- glibc -------------------------------------------------------- */
    const char *(*libc_version)(void) =
        (const char *(*)(void))probe("gnu_get_libc_version");
    if (libc_version) {
        out->kind = ATL_ALLOC_GLIBC;
        snprintf(out->name, sizeof(out->name), "glibc");
        const char *v = libc_version();
        if (v) {
            snprintf(out->version, sizeof(out->version), "%s", v);
            out->version_known = true;
        }
        find_library("libc.so", out->library_path, sizeof(out->library_path));
        return;
    }

    /* Nothing recognised. Reported rather than guessed: a run whose allocator
     * is unknown is one whose results cannot be attributed to anything, and
     * the orchestrator refuses it. */
    find_library("libc.so", out->library_path, sizeof(out->library_path));
}

/* An allocator is tuned through its own environment variable, and the run
 * record has to carry which one was in force.
 *
 * Without this the record cannot distinguish two runs of the same allocator
 * under different settings, and the analysis pools them. That is exactly what
 * happened: four jemalloc decay configurations collapsed into one cell of
 * fifteen repetitions, averaging four different policies into a single
 * meaningless distribution and making the design-versus-configuration
 * question unanswerable. */
static const char *const ATL_TUNING_VARS[] = {
    "MALLOC_CONF",             /* jemalloc   */
    "TCMALLOC_RELEASE_RATE",   /* gperftools */
    "MIMALLOC_OPTIONS",        /* mimalloc   */
    "MALLOC_ARENA_MAX",        /* glibc      */
    "MALLOC_TRIM_THRESHOLD_",
    "MALLOC_MMAP_THRESHOLD_",
    NULL
};

void atl_allocid_write_json(const atl_allocator_id *id, FILE *out)
{
    fprintf(out,
            "{\"kind\":\"%s\",\"name\":\"%s\",\"version\":\"%s\","
            "\"version_known\":%s,\"library\":\"%s\",\"tuning\":{",
            atl_allocator_kind_name(id->kind),
            id->name,
            id->version,
            id->version_known ? "true" : "false",
            id->library_path);

    int first = 1;
    for (int i = 0; ATL_TUNING_VARS[i]; i++) {
        const char *value = getenv(ATL_TUNING_VARS[i]);
        if (!value)
            continue;
        fprintf(out, "%s\"%s\":\"", first ? "" : ",", ATL_TUNING_VARS[i]);
        for (const char *c = value; *c; c++) {
            if (*c == '"' || *c == '\\')
                fputc('\\', out);
            fputc(*c, out);
        }
        fputc('"', out);
        first = 0;
    }
    fprintf(out, "}}");
}
