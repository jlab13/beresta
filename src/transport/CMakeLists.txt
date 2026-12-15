# the directory storage needs nothing; the network ones need libcurl (BRS_TRANSPORT)
set(BRS_TRANSPORT_SOURCES transport.c dir.c xml.c)
if(BRS_TRANSPORT)
  list(APPEND BRS_TRANSPORT_SOURCES http.c s3.c webdav.c relay.c)
else()
  list(APPEND BRS_TRANSPORT_SOURCES nocurl.c)
endif()
brs_module(transport
    SOURCES ${BRS_TRANSPORT_SOURCES}
    DEPS brs_util brs_sync
)
if(BRS_TRANSPORT)
  target_compile_definitions(brs_transport PUBLIC BRS_TRANSPORT_CURL)
  target_link_libraries(brs_transport PUBLIC PkgConfig::CURL)
endif()
