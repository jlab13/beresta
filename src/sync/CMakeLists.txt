brs_module(sync
    SOURCES obj.c sync.c
    DEPS brs_util brs_crypto brs_blob PkgConfig::ZSTD
)
