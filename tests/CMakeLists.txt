# ASan on Linux detects stack use-after-return by default, with a fake stack: large frames (test
# helpers up to 157 KB) called in hot loops make these 50-300x slower there (test_store: 300 s
# instead of 1.6 s). They keep every other check; the rest of the tests keep this one too.
set(BRS_TESTS_NO_UAR test_text test_text_perf test_search test_md test_store test_store_conv test_sync)

# brs_test(<name> <source> DEPS ...): a test executable registered with CTest
function(brs_test name source)
  cmake_parse_arguments(T "" "TIMEOUT" "DEPS" ${ARGN})
  add_executable(${name} ${source})
  target_include_directories(${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR} ${PROJECT_SOURCE_DIR}/tests)
  target_compile_options(${name} PRIVATE ${BRS_WARNINGS} -Wno-missing-prototypes)
  target_link_libraries(${name} PRIVATE ${T_DEPS})
  add_test(NAME ${name} COMMAND ${name})
  if(T_TIMEOUT)
    set_tests_properties(${name} PROPERTIES TIMEOUT ${T_TIMEOUT})
  endif()
  if(name IN_LIST BRS_TESTS_NO_UAR)
    set_tests_properties(${name} PROPERTIES ENVIRONMENT "ASAN_OPTIONS=detect_stack_use_after_return=0")
  endif()
endfunction()

# one directory per module, each owned by the module's author
foreach(module util crypto crdt md search blob store sync transport api cli)
  if(EXISTS ${CMAKE_CURRENT_SOURCE_DIR}/${module}/CMakeLists.txt)
    add_subdirectory(${module})
  endif()
endforeach()

