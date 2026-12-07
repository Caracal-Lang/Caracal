# deletes an executable or a DLL before the link, or renames it if a process uses it
# Windows does not delete or write a file in use, but it renames it

if(NOT DEFINED CARA_FILE)
    message(FATAL_ERROR "CARA_FILE must be defined with -DCARA_FILE=path/to/Caracal.exe")
endif()

# a file that a process still uses stays
file(GLOB CARA_OLD_FILES "${CARA_FILE}.old*")
foreach(CARA_OLD_FILE IN LISTS CARA_OLD_FILES)
    execute_process(COMMAND "${CMAKE_COMMAND}" -E rm -f "${CARA_OLD_FILE}" ERROR_QUIET)
endforeach()

execute_process(COMMAND "${CMAKE_COMMAND}" -E rm -f "${CARA_FILE}" ERROR_QUIET)
if(NOT EXISTS "${CARA_FILE}")
    return()
endif()

set(CARA_OLD_FILE "${CARA_FILE}.old")
set(CARA_OLD_INDEX 0)
while(EXISTS "${CARA_OLD_FILE}")
    math(EXPR CARA_OLD_INDEX "${CARA_OLD_INDEX} + 1")
    set(CARA_OLD_FILE "${CARA_FILE}.old${CARA_OLD_INDEX}")
endwhile()

file(RENAME "${CARA_FILE}" "${CARA_OLD_FILE}")
message(STATUS "A process uses ${CARA_FILE}, renamed it to ${CARA_OLD_FILE}")
