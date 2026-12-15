brs_module(util
    SOURCES common.c buf.c id.c hlc.c utf8.c vv.c
    DEPS PkgConfig::SODIUM
)
