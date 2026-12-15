find_package(Threads REQUIRED)

brs_test(test_transport_dir test_dir.c DEPS brs_transport)
brs_test(test_transport_xml test_xml.c DEPS brs_transport)
# a stand-in for the sync engine, so the round loop is tested on its own
brs_test(test_transport_sync test_sync.c DEPS brs_transport)
if(BRS_TRANSPORT)
  # against local rclone servers (skipped without rclone) and mock servers of our own
  brs_test(test_transport_s3 test_s3.c DEPS brs_transport Threads::Threads TIMEOUT 120)
  brs_test(test_transport_webdav test_webdav.c DEPS brs_transport TIMEOUT 120)
  brs_test(test_transport_relay test_relay.c DEPS brs_transport Threads::Threads TIMEOUT 120)
endif()
