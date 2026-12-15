# TODO(lead): drop the condition once src/store is on main
if(EXISTS ${PROJECT_SOURCE_DIR}/src/store/store.h AND NOT EXISTS ${PROJECT_SOURCE_DIR}/src/api/placeholder.c)
  brs_test(test_api test_api.c DEPS brs_api TIMEOUT 120)
endif()
