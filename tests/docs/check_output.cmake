# Runs PROGRAM with the arguments ARGUMENTS (a list) and passes only when the
# program exits with status 0 and its output has each line of EXPECTED (a
# list), in that order.
#
#   cmake -DPROGRAM=<program> "-DARGUMENTS=<a;b>" "-DEXPECTED=<x;y>" -P check_output.cmake
execute_process(COMMAND "${PROGRAM}" ${ARGUMENTS}
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status STREQUAL "0")
    message(FATAL_ERROR "exit status '${status}', not 0\n${output}${errors}")
endif()
set(rest "${output}")
foreach(line IN LISTS EXPECTED)
    string(FIND "${rest}" "${line}\n" place)
    if(place EQUAL -1)
        message(FATAL_ERROR "no line '${line}' in this order in the output\n${output}")
    endif()
    string(LENGTH "${line}\n" length)
    math(EXPR place "${place} + ${length}")
    string(SUBSTRING "${rest}" ${place} -1 rest)
endforeach()
