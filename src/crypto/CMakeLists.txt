brs_module(crypto
    SOURCES crypto.c
    DEPS brs_util PkgConfig::SODIUM
)
