cmake_minimum_required(VERSION 3.5)

project(rules CXX)
set(VERSION 0.1)

set(CMAKE_POSITION_INDEPENDENT_CODE ON)

if(NOT CMAKE_BUILD_TYPE MATCHES "(Release|Debug)")
  set(CMAKE_BUILD_TYPE Release)
endif()

set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g -Wall -Wextra -Wsign-compare -Wdouble-promotion") # debug, no optimisation
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -Wall -Wextra -Wsign-compare -Wdouble-promotion") # debug, no optimisation

if(COVERALLS)
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} -g -O0 -Wall") # debug, no optimisation
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -g -O0 -Wall") # debug, no optimisation
  set(CMAKE_C_FLAGS "${CMAKE_C_FLAGS} --coverage") # enabling coverage
  set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} --coverage") # enabling coverage
  add_definitions(-DCOVERALLS)
  # The flags of the build type come after CMAKE_C(XX)_FLAGS, so -O3 of a
  # Release build would win over -O0. Inlined and optimised code gives wrong
  # coverage (functions that are "not hit" while their lines are).
  set(CMAKE_C_FLAGS_RELEASE "")
  set(CMAKE_CXX_FLAGS_RELEASE "")
  set(CMAKE_C_FLAGS_RELWITHDEBINFO "")
  set(CMAKE_CXX_FLAGS_RELWITHDEBINFO "")
  set(CMAKE_C_FLAGS_MINSIZEREL "")
  set(CMAKE_CXX_FLAGS_MINSIZEREL "")
endif()

string(TOUPPER ${CMAKE_BUILD_TYPE} BUILD_TYPE)
add_definitions(-D${BUILD_TYPE})
# Objects with the edges of the tables, for the tests
add_definitions(-DRULES_TEST_OBJECTS)

if(NOT WIN32)
  string(ASCII 27 Esc)
  set(ColorReset "${Esc}[m")
  set(ColorBold  "${Esc}[1m")
  set(Red         "${Esc}[31m")
  set(Green       "${Esc}[32m")
  set(Yellow      "${Esc}[33m")
  set(Blue        "${Esc}[34m")
  set(Magenta     "${Esc}[35m")
  set(Cyan        "${Esc}[36m")
  set(White       "${Esc}[37m")
  set(BoldRed     "${Esc}[1;31m")
  set(BoldGreen   "${Esc}[1;32m")
  set(BoldYellow  "${Esc}[1;33m")
  set(BoldBlue    "${Esc}[1;34m")
  set(BoldMagenta "${Esc}[1;35m")
  set(BoldCyan    "${Esc}[1;36m")
  set(BoldWhite   "${Esc}[1;37m")
endif()

include_directories(${PROJECT_SOURCE_DIR})

add_subdirectory(src)

set(${PROJECT_NAME}_files ${src_files} CACHE INTERNAL "")

# The unit tests are written in tests.txt and generated into tests.h
find_program(PYTHON3_EXECUTABLE NAMES python3 python)
if(NOT PYTHON3_EXECUTABLE)
  message(FATAL_ERROR "python3 is required to generate tests.h")
endif()

add_custom_command(
  OUTPUT ${PROJECT_SOURCE_DIR}/tests.h
  COMMAND ${PYTHON3_EXECUTABLE} ${PROJECT_SOURCE_DIR}/gen_tests.py ${PROJECT_SOURCE_DIR}/tests.txt ${PROJECT_SOURCE_DIR}/tests.h
  DEPENDS ${PROJECT_SOURCE_DIR}/tests.txt ${PROJECT_SOURCE_DIR}/gen_tests.py
  COMMENT "Generating tests.h from tests.txt"
  VERBATIM)

add_executable(start main.cpp ${PROJECT_SOURCE_DIR}/tests.h ${${PROJECT_NAME}_files} )

enable_testing()
add_test(NAME rules-regression COMMAND start)

# The benchmarks, see benchmark/README.md. Off by default:
#   cmake -DBENCHMARK=ON ..                                 builds bench_rules
#   cmake -DBENCHMARK=ON -DLUA51_SRC=<lua-5.1.5> ..         also builds bench_lua, to compare with Lua 5.1
option(BENCHMARK "Build the benchmarks" OFF)
if(BENCHMARK)
  add_executable(bench_rules benchmark/rules.cpp ${${PROJECT_NAME}_files})
  target_include_directories(bench_rules PRIVATE ${PROJECT_SOURCE_DIR}/benchmark)
  if(LUA51_SRC)
    # The unpacked Lua 5.1.5 directory, or the src directory in it, absolute or relative to the build or source directory
    set(LUA51_DIR "")
    if(IS_ABSOLUTE "${LUA51_SRC}")
      set(LUA51_BASES "")
    else()
      set(LUA51_BASES "${CMAKE_BINARY_DIR}/" "${PROJECT_SOURCE_DIR}/")
    endif()
    foreach(base ${LUA51_BASES} "")
      foreach(sub "/src" "")
        if(NOT LUA51_DIR AND EXISTS "${base}${LUA51_SRC}${sub}/lua.h")
          get_filename_component(LUA51_DIR "${base}${LUA51_SRC}${sub}" ABSOLUTE)
        endif()
      endforeach()
    endforeach()
    if(NOT LUA51_DIR)
      message(FATAL_ERROR "LUA51_SRC=${LUA51_SRC} has no lua.h: give the unpacked Lua 5.1.5 directory")
    endif()
    enable_language(C)
    file(GLOB LUA51_FILES "${LUA51_DIR}/*.c")
    list(FILTER LUA51_FILES EXCLUDE REGEX "/(lua|luac|print)\\.c$")
    add_executable(bench_lua benchmark/lua.c ${LUA51_FILES})
    target_include_directories(bench_lua PRIVATE ${PROJECT_SOURCE_DIR}/benchmark ${LUA51_DIR})
    target_compile_definitions(bench_lua PRIVATE LUA_USE_POSIX)
    set_source_files_properties(${LUA51_FILES} benchmark/lua.c PROPERTIES COMPILE_FLAGS "-w")
    target_link_libraries(bench_lua m dl)
  endif()
endif()
