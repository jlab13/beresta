brs_test(test_sync_obj test_obj.c DEPS brs_sync)
target_link_libraries(test_sync_obj PRIVATE PkgConfig::ZSTD)
brs_test(test_sync test_sync.c DEPS brs_sync TIMEOUT 900)
