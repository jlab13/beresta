# libberesta: the public API (include/beresta/beresta.h) over all the modules
brs_module(api
    SOURCES lib.c editor.c sync.c pairing.c html.c
    DEPS brs_store brs_sync brs_blob brs_md brs_transport
)
# brs_lib_sync_start() performs the requests on a thread of its own
find_package(Threads REQUIRED)
target_link_libraries(brs_api PUBLIC Threads::Threads)
