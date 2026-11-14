/* Identifying the allocator actually in force.
 *
 * The harness is launched with an allocator preloaded, so in principle the
 * launcher knows which one it asked for. That is not good enough. A preload
 * that silently failed -- wrong path, missing dependency, an LD_PRELOAD entry
 * the dynamic linker quietly skipped -- produces a run that looks perfect and
 * is actually glibc again. A campaign comparing four allocators where two of
 * the cells are secretly the same allocator would produce a clean,
 * reproducible, entirely wrong result.
 *
 * So the harness asks the process itself, at run time, and records the answer
 * next to every number. Identification is by symbol probe through
 * dlsym(RTLD_DEFAULT): each allocator exports something no other one does.
 * Version strings come from each allocator's own interface where it has one,
 * because the version matters -- jemalloc's decay behaviour and tcmalloc's
 * release policy have both changed between releases in ways that would move
 * these results.
 *
 * If the probe disagrees with what the orchestrator intended, the run is
 * rejected rather than recorded.
 */
#ifndef ATL_ALLOCID_H
#define ATL_ALLOCID_H

#include <stdbool.h>
#include <stdio.h>

typedef enum {
    ATL_ALLOC_UNKNOWN = 0,
    ATL_ALLOC_GLIBC   = 1,
    ATL_ALLOC_JEMALLOC = 2,
    ATL_ALLOC_TCMALLOC = 3,
    ATL_ALLOC_MIMALLOC = 4
} atl_allocator_kind;

#define ATL_ALLOC_NAME_MAX 64
#define ATL_ALLOC_VERSION_MAX 128
#define ATL_ALLOC_PATH_MAX 512

typedef struct {
    atl_allocator_kind kind;
    char name[ATL_ALLOC_NAME_MAX];
    char version[ATL_ALLOC_VERSION_MAX];
    char library_path[ATL_ALLOC_PATH_MAX];  /* from /proc/self/maps, if found */
    bool version_known;
} atl_allocator_id;

/* Probe the running process. Always succeeds: an allocator it does not
 * recognise is reported as unknown with whatever was learned, which is more
 * useful than refusing to answer. */
void atl_allocid_detect(atl_allocator_id *out);

const char *atl_allocator_kind_name(atl_allocator_kind kind);

/* Parse a name as the orchestrator spells it, for the intended-versus-actual
 * check. */
bool atl_allocator_kind_parse(const char *name, atl_allocator_kind *out);

void atl_allocid_write_json(const atl_allocator_id *id, FILE *out);

/* Find the mapped path of the library whose name contains `needle`, by
 * scanning /proc/self/maps text. Separated out so it can be tested against a
 * captured fixture rather than against whatever this machine has mapped. */
bool atl_allocid_find_mapping(const char *maps_text, const char *needle,
                              char *out, size_t out_len);

#endif /* ATL_ALLOCID_H */
