# Fails when object files call the C heap or the global operator new or delete
# (docs/c-api-rules.md, rule 7.2). rakit_add_heap_check() in RakitBuild.cmake
# runs this script as a test.
#
#   cmake -DNM=<nm> -DOBJECTS=<file>|<file>|... -P RakitHeapCheck.cmake

cmake_minimum_required(VERSION 3.28)

string(REPLACE "|" ";" objects "${OBJECTS}")
if(NOT objects)
    message(FATAL_ERROR "heap check: no object files")
endif()

# C heap functions, and the prefixes of the mangled names of the global
# operator new, new[], delete and delete[].
set(heap_functions malloc calloc realloc free aligned_alloc posix_memalign memalign valloc)
set(heap_operator_regex "^_Z(nw|na|dl|da)")

set(found "")
set(flagged_objects_text "")
foreach(object IN LISTS objects)
    execute_process(COMMAND "${NM}" -u "${object}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "heap check: ${NM} failed on ${object}\n${error}")
    endif()
    string(REPLACE "\n" ";" lines "${output}")
    set(object_flagged FALSE)
    foreach(line IN LISTS lines)
        # GNU nm prints "U name". macOS nm prints the name with a leading "_".
        string(REGEX REPLACE "^.*[ \t]" "" symbol "${line}")
        if(APPLE_NAMES)
            string(REGEX REPLACE "^_" "" symbol "${symbol}")
        endif()
        if(symbol IN_LIST heap_functions OR symbol MATCHES "${heap_operator_regex}")
            list(APPEND found "${symbol} (${object})")
            set(object_flagged TRUE)
        endif()
    endforeach()
    if(object_flagged)
        string(APPEND flagged_objects_text "\nAll undefined symbols of ${object}:\n${output}")
    endif()
endforeach()

if(found)
    list(SORT found)
    list(JOIN found "\n  " found_text)
    message(FATAL_ERROR "heap check: the code calls the heap:\n  ${found_text}\n"
                        "${flagged_objects_text}")
endif()
list(LENGTH objects count)
message(STATUS "heap check: ${count} object files, no heap calls")
