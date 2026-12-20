/* A host allocator on the C heap, for rkau_context_desc.allocator. malloc
 * does not take an alignment, so each block is larger: the aligned block
 * starts after the start of the heap block, which free needs, is kept in
 * front of it. */
#ifndef RAKIT_AUDIO_DOCS_HEAP_ALLOCATOR_H
#define RAKIT_AUDIO_DOCS_HEAP_ALLOCATOR_H

#include "rakit_audio.h"

#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void* heap_allocate(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag) {
    (void)user_data;
    (void)tag;
    unsigned char* base = malloc(size + alignment + sizeof(void*));
    if (base == NULL) {
        return NULL;
    }
    uintptr_t start = (uintptr_t)(base + sizeof(void*));
    start = (start + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    memcpy((unsigned char*)start - sizeof(void*), &base, sizeof(void*));
    return (void*)start;
}

static void heap_deallocate(void* user_data, void* memory, size_t size, size_t alignment,
                            rkau_memory_tag tag) {
    (void)user_data;
    (void)size;
    (void)alignment;
    (void)tag;
    void* base = NULL;
    memcpy(&base, (unsigned char*)memory - sizeof(void*), sizeof(void*));
    free(base);
}

#endif /* RAKIT_AUDIO_DOCS_HEAP_ALLOCATOR_H */
