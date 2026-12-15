brs_module(blob
    SOURCES blob.c
    DEPS brs_util brs_crypto PkgConfig::SODIUM
)
