add_custom_target(copy_core_files_buildstep ALL
    COMMAND ${CMAKE_COMMAND}
        -DCARA_SOURCE_DIRECTORY="${CARA_ROOT_DIR}/Core"
        -DCARA_DESTINATION_DIRECTORY="${CMAKE_BINARY_DIR}/Core"
        -P "${CARA_ROOT_DIR}/CMake/SyncDirectory.cmake"
    COMMAND ${CMAKE_COMMAND}
        -DCARA_SOURCE_DIRECTORY="${CARA_ROOT_DIR}/Prelude"
        -DCARA_DESTINATION_DIRECTORY="${CMAKE_BINARY_DIR}/Prelude"
        -P "${CARA_ROOT_DIR}/CMake/SyncDirectory.cmake"
    COMMAND ${CMAKE_COMMAND} -E make_directory "${CMAKE_BINARY_DIR}/Debugger"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CARA_ROOT_DIR}/Debugger/caracal_lldb.py"
        "${CMAKE_BINARY_DIR}/Debugger/caracal_lldb.py"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CARA_ROOT_DIR}/Debugger/Caracal.natvis"
        "${CMAKE_BINARY_DIR}/Debugger/Caracal.natvis"
    COMMENT "Synchronizing Core and Prelude files, the lldb formatters and the Natvis file to build directory"
)
