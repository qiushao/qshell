# Build the pinned C sources without a parser generator or network access.
add_library(qshell_tree_sitter STATIC runtime/lib/src/lib.c)
target_include_directories(qshell_tree_sitter PUBLIC runtime/lib/include PRIVATE runtime/lib/src)
target_compile_definitions(qshell_tree_sitter PRIVATE _POSIX_C_SOURCE=200112L _DEFAULT_SOURCE _BSD_SOURCE _DARWIN_C_SOURCE)
set_target_properties(qshell_tree_sitter PROPERTIES AUTOMOC OFF AUTOUIC OFF C_STANDARD 11 C_STANDARD_REQUIRED ON)

foreach(grammar c cpp java javascript bash)
    target_sources(qshell_tree_sitter PRIVATE "${grammar}/src/parser.c")
    if(EXISTS "${CMAKE_CURRENT_SOURCE_DIR}/${grammar}/src/scanner.c")
        target_sources(qshell_tree_sitter PRIVATE "${grammar}/src/scanner.c")
        set_source_files_properties("${grammar}/src/scanner.c" PROPERTIES
                INCLUDE_DIRECTORIES "${CMAKE_CURRENT_SOURCE_DIR}/${grammar}/src")
    endif()
endforeach()

if(MSVC)
    target_compile_options(qshell_tree_sitter PRIVATE /wd4244 /wd4267)
endif()
