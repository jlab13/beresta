# libberesta: the public API (include/beresta/beresta.h) over all the modules
brs_module(api
    SOURCES lib.c editor.c sync.c
    DEPS brs_store brs_sync brs_blob brs_md brs_transport
)
