cmake_minimum_required(VERSION 3.12)
project(qsession LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 17)

add_executable(qsession qsession.cpp)
if (CMAKE_SYSTEM_NAME STREQUAL "Linux")
    target_link_libraries(qsession PRIVATE util)
endif ()

include(GNUInstallDirs)
install(TARGETS qsession
        RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR}
)
