# Runs PROGRAM --auto and passes only when the program exits with status 1
# and its error output has the text EXPECTED. A crash, a sanitizer report
# with another status, or a success fails.
#
#   cmake -DPROGRAM=<program> -DEXPECTED=<text> -P check_auto_fails.cmake
execute_process(COMMAND "${PROGRAM}" --auto
    RESULT_VARIABLE status OUTPUT_VARIABLE output ERROR_VARIABLE errors)
if(NOT status STREQUAL "1")
    message(FATAL_ERROR "exit status '${status}', not 1\n${output}${errors}")
endif()
string(FIND "${errors}" "${EXPECTED}" place)
if(place EQUAL -1)
    message(FATAL_ERROR "no line '${EXPECTED}' in the error output\n${errors}")
endif()
