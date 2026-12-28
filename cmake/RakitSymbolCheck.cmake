# Fails when object files have a symbol with a name that matches a regular
# expression, for example code of a decoder that a build option leaves out.
# rakit_add_symbol_check() in RakitBuild.cmake runs this script as a test.
#
#   cmake -DNM=<nm> -DOBJECTS=<file>|<file>|... -DREGEX=<regex> -P RakitSymbolCheck.cmake

cmake_minimum_required(VERSION 3.28)

string(REPLACE "|" ";" objects "${OBJECTS}")
if(NOT objects OR REGEX STREQUAL "")
    message(FATAL_ERROR "symbol check: no object files or no expression")
endif()

set(found "")
foreach(object IN LISTS objects)
    execute_process(COMMAND "${NM}" "${object}"
                    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE error)
    if(NOT status EQUAL 0)
        message(FATAL_ERROR "symbol check: ${NM} failed on ${object}\n${error}")
    endif()
    string(REPLACE "\n" ";" lines "${output}")
    foreach(line IN LISTS lines)
        if(line MATCHES "${REGEX}")
            list(APPEND found "${line} (${object})")
        endif()
    endforeach()
endforeach()

if(found)
    list(JOIN found "\n  " found_text)
    message(FATAL_ERROR "symbol check: the code has these symbols:\n  ${found_text}")
endif()
list(LENGTH objects count)
message(STATUS "symbol check: ${count} object files, no symbol matches")
