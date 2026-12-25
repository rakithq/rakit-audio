# Shared build rules for Rakit libraries.
#
# Include this file once from the top-level CMakeLists.txt, after project().
# The compile options apply to this directory and below only, so a game that
# adds the library with add_subdirectory() keeps its own settings.

include_guard(DIRECTORY)
include(GNUInstallDirs)

set(RAKIT_SANITIZE "" CACHE STRING
    "Sanitizers to turn on, as a list: address, undefined, thread")
option(RAKIT_WARNINGS_AS_ERRORS "Treat compiler warnings as errors" OFF)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)
set(CMAKE_C_EXTENSIONS OFF)
set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
# The libraries do not use C++ modules, so skip the module dependency scan.
set(CMAKE_CXX_SCAN_FOR_MODULES OFF)
set(CMAKE_CXX_VISIBILITY_PRESET hidden)
set(CMAKE_C_VISIBILITY_PRESET hidden)
set(CMAKE_VISIBILITY_INLINES_HIDDEN ON)
set(CMAKE_POSITION_INDEPENDENT_CODE ON)

# Console-safe C++: no exceptions and no RTTI anywhere in the project,
# tests included, so that every target sees the same standard library mode.
if(MSVC)
    string(REGEX REPLACE "/EH[a-z]*-?" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    string(REGEX REPLACE "/GR-?" "" CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS}")
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:/EHs-c->
        $<$<COMPILE_LANGUAGE:CXX>:/GR->
        $<$<COMPILE_LANGUAGE:CXX>:/permissive->
        $<$<COMPILE_LANGUAGE:CXX>:/Zc:__cplusplus>
        /utf-8 /Zc:preprocessor)
    add_compile_definitions($<$<COMPILE_LANGUAGE:CXX>:_HAS_EXCEPTIONS=0>)
    add_compile_options(/W4)
    if(RAKIT_WARNINGS_AS_ERRORS)
        add_compile_options(/WX)
        add_link_options(/WX)
    endif()
else()
    add_compile_options(
        $<$<COMPILE_LANGUAGE:CXX>:-fno-exceptions>
        $<$<COMPILE_LANGUAGE:CXX>:-fno-rtti>)
    add_compile_options(
        -Wall -Wextra -Wpedantic -Wshadow -Wconversion -Wsign-conversion
        -Wcast-align -Wnull-dereference -Wdouble-promotion -Wformat=2
        # A build option that is used with no value, for example in a file
        # that does not include the build options header, is an error and
        # not a silent 0 (docs/c-api-rules.md, section 10).
        -Wundef
        $<$<COMPILE_LANGUAGE:CXX>:-Wold-style-cast>
        $<$<COMPILE_LANGUAGE:CXX>:-Wnon-virtual-dtor>
        $<$<COMPILE_LANGUAGE:CXX>:-Woverloaded-virtual>)
    if(RAKIT_WARNINGS_AS_ERRORS)
        add_compile_options(-Werror)
    endif()
endif()

if(RAKIT_SANITIZE)
    if(MSVC)
        foreach(sanitizer IN LISTS RAKIT_SANITIZE)
            if(NOT sanitizer STREQUAL "address")
                message(FATAL_ERROR "MSVC supports only the address sanitizer, not '${sanitizer}'")
            endif()
        endforeach()
        # /RTC checks do not work together with the address sanitizer.
        foreach(var CMAKE_C_FLAGS_DEBUG CMAKE_CXX_FLAGS_DEBUG)
            string(REGEX REPLACE "/RTC[1csu]*" "" ${var} "${${var}}")
        endforeach()
        add_compile_options(/fsanitize=address /Zi)
        add_link_options(/INCREMENTAL:NO /DEBUG)
    else()
        list(JOIN RAKIT_SANITIZE "," sanitizers)
        add_compile_options(-fsanitize=${sanitizers} -fno-omit-frame-pointer -g)
        add_link_options(-fsanitize=${sanitizers})
        if("undefined" IN_LIST RAKIT_SANITIZE)
            # vptr checks need RTTI, which the project turns off.
            add_compile_options(-fno-sanitize=vptr -fno-sanitize-recover=all)
            add_link_options(-fno-sanitize=vptr)
        endif()
    endif()
endif()

# Sets up the public library target: export macro, shared library version,
# include directories and install rules.
#   rakit_configure_library(<target> PREFIX <C macro prefix> VERSION <x.y.z>)
function(rakit_configure_library target)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "PREFIX;VERSION" "")
    target_include_directories(${target} PUBLIC
        $<BUILD_INTERFACE:${PROJECT_SOURCE_DIR}/include>
        $<INSTALL_INTERFACE:${CMAKE_INSTALL_INCLUDEDIR}>)
    get_target_property(type ${target} TYPE)
    if(type STREQUAL "SHARED_LIBRARY")
        target_compile_definitions(${target} PUBLIC ${arg_PREFIX}_SHARED PRIVATE ${arg_PREFIX}_BUILD)
        string(REPLACE "." ";" parts "${arg_VERSION}")
        list(GET parts 0 major)
        list(GET parts 1 minor)
        # Before 1.0, a new minor version can break the ABI
        # (docs/c-api-rules.md, rule 8), so it is part of the soname.
        if(major EQUAL 0)
            set(soversion "0.${minor}")
        else()
            set(soversion "${major}")
        endif()
        set_target_properties(${target} PROPERTIES VERSION ${arg_VERSION} SOVERSION ${soversion})
    endif()
    install(TARGETS ${target}
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
        LIBRARY DESTINATION ${CMAKE_INSTALL_LIBDIR}
        ARCHIVE DESTINATION ${CMAKE_INSTALL_LIBDIR})
    install(DIRECTORY ${PROJECT_SOURCE_DIR}/include/ DESTINATION ${CMAKE_INSTALL_INCLUDEDIR})
endfunction()

# Adds a test that fails when the object files of the targets call the C heap
# or the global operator new or delete (docs/c-api-rules.md, rule 7.2). The
# test uses nm, so there is no test with MSVC. With EXPECT_HEAP_CALLS, the test
# passes only when the check finds a heap call: a self-test of the check.
#   rakit_add_heap_check(<name> TARGETS <targets...> [EXPECT_HEAP_CALLS])
function(rakit_add_heap_check name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "EXPECT_HEAP_CALLS" "" "TARGETS")
    if(MSVC OR NOT CMAKE_NM)
        message(STATUS "${name}: no nm, so there is no heap check")
        return()
    endif()
    set(objects "")
    foreach(target IN LISTS arg_TARGETS)
        list(APPEND objects "$<JOIN:$<TARGET_OBJECTS:${target}>,|>")
    endforeach()
    list(JOIN objects "|" objects)
    add_test(NAME ${name}
        COMMAND ${CMAKE_COMMAND} "-DNM=${CMAKE_NM}" "-DOBJECTS=${objects}"
            "-DAPPLE_NAMES=${APPLE}"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/RakitHeapCheck.cmake")
    if(arg_EXPECT_HEAP_CALLS)
        set_tests_properties(${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "the code calls the heap:.*_Znw.*malloc")
    endif()
endfunction()

# Adds a test that the object files of the targets have no symbol that matches
# the regular expression REGEX. With EXPECT_SYMBOLS, the test passes when they
# have one: it shows that the check can fail. There is no check with MSVC, which
# has no nm.
#   rakit_add_symbol_check(<name> TARGETS <targets...> REGEX <regex> [EXPECT_SYMBOLS])
function(rakit_add_symbol_check name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "EXPECT_SYMBOLS" "REGEX" "TARGETS")
    if(MSVC OR NOT CMAKE_NM)
        message(STATUS "${name}: no nm, so there is no symbol check")
        return()
    endif()
    set(objects "")
    foreach(target IN LISTS arg_TARGETS)
        list(APPEND objects "$<JOIN:$<TARGET_OBJECTS:${target}>,|>")
    endforeach()
    list(JOIN objects "|" objects)
    add_test(NAME ${name}
        COMMAND ${CMAKE_COMMAND} "-DNM=${CMAKE_NM}" "-DOBJECTS=${objects}"
            "-DREGEX=${arg_REGEX}"
            -P "${CMAKE_CURRENT_FUNCTION_LIST_DIR}/RakitSymbolCheck.cmake")
    if(arg_EXPECT_SYMBOLS)
        set_tests_properties(${name} PROPERTIES
            PASS_REGULAR_EXPRESSION "the code has these symbols:")
    endif()
endfunction()

# Adds a test program that uses the Rakit test runner and registers it with
# CTest.
#   rakit_add_test(<name> SOURCES <files...> LIBRARIES <targets...> [SHARDS <count>])
#
# SHARDS is for a program that takes long: CTest gets <count> tests, <name>_1
# to <name>_<count>, and each runs its part of the test cases. CTest can then
# run them at the same time.
function(rakit_add_test name)
    cmake_parse_arguments(PARSE_ARGV 1 arg "" "SHARDS" "SOURCES;LIBRARIES")
    add_executable(${name} ${arg_SOURCES})
    target_link_libraries(${name} PRIVATE rakit_test_runner ${arg_LIBRARIES})
    if(arg_SHARDS)
        foreach(shard RANGE 1 ${arg_SHARDS})
            add_test(NAME ${name}_${shard} COMMAND ${name} --shard ${shard}/${arg_SHARDS})
        endforeach()
    else()
        add_test(NAME ${name} COMMAND ${name})
    endif()
endfunction()
