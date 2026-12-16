brs_module(sync
    SOURCES obj.c sync.c
    DEPS brs_util brs_crypto PkgConfig::ZSTD
)
