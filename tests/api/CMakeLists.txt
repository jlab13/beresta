brs_test(test_api test_api.c DEPS brs_api TIMEOUT 120)

# the API as Swift imports it (the module map, nullability, closed enums): compiled and run by
# the test itself, on macOS when swiftc is there
if(APPLE)
  find_program(BRS_SWIFTC swiftc)
  if(BRS_SWIFTC)
    set(swift_flags "")
    if(BRS_SANITIZE)
      list(APPEND swift_flags -sanitize=address,undefined)
    endif()
    foreach(lib brs_api brs_store brs_sync brs_transport brs_blob brs_md brs_search brs_crdt brs_crypto brs_util
                brs_sqlite brs_tsmd brs_treesitter brs_utf8proc)
      list(APPEND swift_flags $<TARGET_FILE:${lib}>)
    endforeach()
    list(APPEND swift_flags ${SODIUM_LDFLAGS} ${ZSTD_LDFLAGS} ${CURL_LDFLAGS})
    add_test(NAME test_api_swift
             COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/swift/run.sh ${BRS_SWIFTC} ${PROJECT_SOURCE_DIR}/include
                     ${CMAKE_CURRENT_BINARY_DIR}/swift_api ${swift_flags})
    set_tests_properties(test_api_swift PROPERTIES TIMEOUT 300)
  endif()
endif()
