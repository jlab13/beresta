# Vendored sources, built with their own warnings off: they are not ours to fix. Versions and
# checksums are in third_party/README.md. Optimized in every build type (a debug build too): at
# -O0 tree-sitter takes a third of a second per parse of a long note under the sanitizers, and
# the app parses at every key.

# SQLite: FTS5 for the search, no extension loading, double-quoted strings off
add_library(brs_sqlite STATIC sqlite/sqlite3.c)
target_include_directories(brs_sqlite SYSTEM PUBLIC sqlite)
target_compile_definitions(brs_sqlite
    PRIVATE
    SQLITE_ENABLE_FTS5
    SQLITE_DQS=0
    SQLITE_THREADSAFE=2
    SQLITE_OMIT_LOAD_EXTENSION
    SQLITE_OMIT_DEPRECATED
    SQLITE_DEFAULT_MEMSTATUS=0
    SQLITE_DEFAULT_WAL_SYNCHRONOUS=1
    SQLITE_LIKE_DOESNT_MATCH_BLOBS
    SQLITE_USE_ALLOCA
)
target_compile_options(brs_sqlite PRIVATE -w -O2)
find_package(Threads REQUIRED)
target_link_libraries(brs_sqlite PUBLIC Threads::Threads ${CMAKE_DL_LIBS})
if(UNIX AND NOT APPLE)
  target_link_libraries(brs_sqlite PUBLIC m)
endif()

# tree-sitter runtime: lib.c includes the rest
add_library(brs_treesitter STATIC tree-sitter/src/lib.c)
target_include_directories(brs_treesitter SYSTEM PUBLIC tree-sitter/include PRIVATE tree-sitter/src)
target_compile_options(brs_treesitter PRIVATE -w -O2)

# tree-sitter-markdown: the block grammar (tree_sitter_markdown) and the inline one
# (tree_sitter_markdown_inline), each with its external scanner
add_library(brs_tsmd STATIC
    tree-sitter-markdown/block/parser.c
    tree-sitter-markdown/block/scanner.c
    tree-sitter-markdown/inline/parser.c
    tree-sitter-markdown/inline/scanner.c
)
set_source_files_properties(tree-sitter-markdown/block/parser.c tree-sitter-markdown/block/scanner.c
    PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/tree-sitter-markdown/block)
set_source_files_properties(tree-sitter-markdown/inline/parser.c tree-sitter-markdown/inline/scanner.c
    PROPERTIES INCLUDE_DIRECTORIES ${CMAKE_CURRENT_SOURCE_DIR}/tree-sitter-markdown/inline)
target_compile_options(brs_tsmd PRIVATE -w -O2)
target_link_libraries(brs_tsmd PUBLIC brs_treesitter)

# utf8proc: utf8proc.c includes utf8proc_data.c
add_library(brs_utf8proc STATIC utf8proc/utf8proc.c)
target_include_directories(brs_utf8proc SYSTEM PUBLIC utf8proc)
target_compile_definitions(brs_utf8proc PUBLIC UTF8PROC_STATIC)
target_compile_options(brs_utf8proc PRIVATE -w -O2)
