# Self-test of the test runner. If the runner breaks, every test can pass, so
# this script runs it with test cases that pass and fail on purpose, and checks
# its exit status and output.
#
#   cmake -DCASES=<program> -DNO_CASES=<program> -P check_runner.cmake

# Runs a command. Sets `status` and `output` (stdout and stderr) in the caller.
function(run)
    execute_process(COMMAND ${ARGN} RESULT_VARIABLE result OUTPUT_VARIABLE text
                    ERROR_VARIABLE text)
    set(status "${result}" PARENT_SCOPE)
    set(output "${text}" PARENT_SCOPE)
endfunction()

function(expect_status what expected)
    if(NOT status STREQUAL expected)
        message(SEND_ERROR "${what}: exit status is ${status}, not ${expected}\n${output}")
    endif()
endfunction()

function(expect_output what text)
    string(FIND "${output}" "${text}" at)
    if(at EQUAL -1)
        message(SEND_ERROR "${what}: no '${text}' in the output\n${output}")
    endif()
endfunction()

function(expect_no_output what text)
    string(FIND "${output}" "${text}" at)
    if(NOT at EQUAL -1)
        message(SEND_ERROR "${what}: '${text}' is in the output\n${output}")
    endif()
endfunction()

run("${CASES}" "passing case")
expect_status("passing case" 0)
expect_output("passing case" "1 test cases run, 0 failed")

run("${CASES}" "failing checks")
expect_status("failing CHECK" 1)
expect_output("failing CHECK" "check failed: one == 2")
expect_output("CHECK goes on after a failure" "check failed: one == 3")
expect_output("failing CHECK" "FAILED: failing checks")

run("${CASES}" "failing require")
expect_status("failing REQUIRE" 1)
expect_output("failing REQUIRE" "check failed: one == 2")
expect_no_output("REQUIRE stops the test case" "reached_after_require")

run("${CASES}")
expect_status("all test cases" 1)
expect_output("all test cases" "3 test cases run, 2 failed")

run("${CASES}" "no such name")
expect_status("filter with no match" 1)
expect_output("filter with no match" "no test case name contains 'no such name'")

run("${CASES}" --list)
expect_status("--list" 0)
expect_output("--list" "passing case")
expect_output("--list" "failing checks")
expect_output("--list" "failing require")
expect_no_output("--list runs no test case" "check failed")

# Each test case is in one shard.
run("${CASES}" --shard 1/2)
expect_status("first shard" 1)
expect_output("first shard" "FAILED: failing require")
expect_no_output("first shard" "FAILED: failing checks")
expect_output("first shard" "2 test cases run, 1 failed")
run("${CASES}" --shard 2/2)
expect_status("second shard" 1)
expect_output("second shard" "FAILED: failing checks")
expect_output("second shard" "1 test cases run, 1 failed")
run("${CASES}" --shard 2/2 --list)
expect_status("--list of a shard" 0)
expect_output("--list of a shard" "failing checks")
expect_no_output("--list of a shard" "failing require")

run("${CASES}" --shard 4/4)
expect_status("shard with no test case" 1)
expect_output("shard with no test case" "no test case is in shard 4/4")

foreach(shard "0/2" "3/2" "1" "1/" "/2" "a/b" "1/2x" "1/0" "-1/2" "99999999999/99999999999")
    run("${CASES}" "passing case" --shard "${shard}")
    expect_status("--shard ${shard}" 1)
    expect_output("--shard ${shard}" "--shard needs NUMBER/COUNT")
endforeach()
run("${CASES}" --shard)
expect_status("--shard with no value" 1)
expect_output("--shard with no value" "--shard needs NUMBER/COUNT")

run("${NO_CASES}")
expect_status("program with no test case" 1)
expect_output("program with no test case" "0 test cases run")
