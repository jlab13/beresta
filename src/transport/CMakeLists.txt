# the directory storage needs nothing; the network ones need libcurl (BRS_TRANSPORT)
brs_module(transport
    SOURCES placeholder.c
    DEPS brs_util brs_sync
)
if(BRS_TRANSPORT)
  target_compile_definitions(brs_transport PUBLIC BRS_TRANSPORT_CURL)
  target_link_libraries(brs_transport PUBLIC PkgConfig::CURL)
endif()
