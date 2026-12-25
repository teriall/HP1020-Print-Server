cmake_minimum_required(VERSION 3.22)
include($ENV{IDF_PATH}/tools/cmake/project.cmake)
idf_build_set_property(MINIMAL_BUILD ON)
set(PROJECT_VER "1.1.2")
# IDF checks the signing key during project configuration.
idf_build_get_property(idf_python PYTHON)
execute_process(
    COMMAND "${idf_python}" "${CMAKE_CURRENT_SOURCE_DIR}/tools/ota_key.py"
    COMMAND_ERROR_IS_FATAL ANY
)
project(hp1020_printserver)
