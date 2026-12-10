# Writes OUTPUT: a header with the commit of SOURCE_DIR as RAKIT_BENCH_COMMIT,
# with "-dirty" when the tree has changes that are not committed. GIT_EXECUTABLE
# names git, or else the script looks for it in PATH.
# The benchmark build runs it at each build, not only at the configure, so
# that the results name the commit that was built. It writes the file only
# when the commit changed, so that the programs are not built again for
# nothing.
set(_commit "unknown")
if(NOT GIT_EXECUTABLE)
    find_package(Git QUIET)
endif()
if(GIT_EXECUTABLE)
    # No tag matches the pattern, so the result is the commit, not a tag.
    execute_process(COMMAND "${GIT_EXECUTABLE}" describe --always --dirty --abbrev=12
            --match "no-tag-matches-this"
        WORKING_DIRECTORY "${SOURCE_DIR}"
        OUTPUT_VARIABLE _head OUTPUT_STRIP_TRAILING_WHITESPACE ERROR_QUIET)
    if(_head)
        set(_commit "${_head}")
    endif()
endif()
set(_text "#pragma once\n#define RAKIT_BENCH_COMMIT \"${_commit}\"\n")
set(_old "")
if(EXISTS "${OUTPUT}")
    file(READ "${OUTPUT}" _old)
endif()
if(NOT _old STREQUAL _text)
    file(WRITE "${OUTPUT}" "${_text}")
endif()
