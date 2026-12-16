brs_test(test_store_op test_store_op.c DEPS brs_store)
# these need src/md (and src/sync) built from their sources: they join once those are on main
if(NOT EXISTS ${PROJECT_SOURCE_DIR}/src/md/placeholder.c)
  brs_test(test_store test_store.c DEPS brs_store TIMEOUT 300)
  brs_test(test_store_conv test_store_conv.c DEPS brs_store TIMEOUT 300)
  if(NOT EXISTS ${PROJECT_SOURCE_DIR}/src/sync/placeholder.c)
    brs_test(test_store_sync test_store_sync.c DEPS brs_store brs_sync TIMEOUT 300)
  endif()
endif()
