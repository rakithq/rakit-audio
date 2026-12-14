/*
 * A heap allocator for the test hosts written in C. It keeps the start of
 * each heap block in front of the aligned block. When user_data is not null,
 * it is an int that counts the live blocks.
 */
#ifndef RAKIT_AUDIO_C_HEAP_ALLOCATOR_H
#define RAKIT_AUDIO_C_HEAP_ALLOCATOR_H

#include "rakit_audio.h"

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

static void* c_heap_allocate(void* user_data, size_t size, size_t alignment, rkau_memory_tag tag) {
    (void)tag;
    unsigned char* base = malloc(size + alignment + sizeof(void*));
    if (base == NULL) {
        return NULL;
    }
    if (user_data != NULL) {
        ++*(int*)user_data;
    }
    uintptr_t start = (uintptr_t)(base + sizeof(void*));
    start = (start + alignment - 1u) & ~(uintptr_t)(alignment - 1u);
    memcpy((unsigned char*)start - sizeof(void*), &base, sizeof(void*));
    return (void*)start;
}

static void c_heap_deallocate(void* user_data, void* memory, size_t size, size_t alignment,
                              rkau_memory_tag tag) {
    (void)size;
    (void)alignment;
    (void)tag;
    if (user_data != NULL) {
        --*(int*)user_data;
    }
    void* base = NULL;
    memcpy(&base, (unsigned char*)memory - sizeof(void*), sizeof(void*));
    free(base);
}

#endif /* RAKIT_AUDIO_C_HEAP_ALLOCATOR_H */
