# The Linux app: C + GTK 4 + libadwaita (docs/design.md §14). Every .c under src/ but main.c goes
# into the static library beresta_app, which the app and the tests link; a new file needs no
# change here (CONFIGURE_DEPENDS globs).

pkg_check_modules(GTKAPP QUIET IMPORTED_TARGET gtk4>=4.16 libadwaita-1>=1.7 gtksourceview-5>=5.10 libsecret-1>=0.20 libqrencode)
if(NOT GTKAPP_FOUND)
  message(STATUS "apps/linux skipped: needs gtk4 4.16, libadwaita-1 1.7, gtksourceview-5, libsecret-1, libqrencode")
  return()
endif()
# optional: spell checking while typing, and reading QR codes from pictures (the first run)
pkg_check_modules(SPELLING QUIET IMPORTED_TARGET libspelling-1)
pkg_check_modules(ZBAR QUIET IMPORTED_TARGET zbar)
find_program(GLIB_COMPILE_RESOURCES glib-compile-resources REQUIRED)
find_program(GLIB_COMPILE_SCHEMAS glib-compile-schemas REQUIRED)
find_program(XGETTEXT xgettext REQUIRED)
find_program(MSGFMT msgfmt REQUIRED)
find_package(Python3 REQUIRED COMPONENTS Interpreter)
include(GNUInstallDirs)

set(APP_ID net.jlab13.beresta)
set(APP_DATA ${CMAKE_CURRENT_BINARY_DIR}/data)
set(APP_LOCALE ${CMAKE_CURRENT_BINARY_DIR}/locale)
file(MAKE_DIRECTORY ${APP_DATA})


# ==== resources: style.css and our symbolic icons (data/resources/icons/*.svg) ====

# the manifest lists whatever is there, so a part adds an icon without touching a shared file
file(GLOB APP_ICONS CONFIGURE_DEPENDS RELATIVE ${CMAKE_CURRENT_SOURCE_DIR}/data/resources ${CMAKE_CURRENT_SOURCE_DIR}/data/resources/icons/*.svg)
set(APP_GRESOURCE "<?xml version=\"1.0\" encoding=\"UTF-8\"?>\n<gresources>\n  <gresource prefix=\"/net/jlab13/beresta\">\n")
string(APPEND APP_GRESOURCE "    <file>style.css</file>\n")
set(APP_RESOURCE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/data/resources/style.css)
foreach(icon ${APP_ICONS})
  get_filename_component(name ${icon} NAME)
  string(APPEND APP_GRESOURCE "    <file alias=\"icons/scalable/actions/${name}\" preprocess=\"xml-stripblanks\">${icon}</file>\n")
  list(APPEND APP_RESOURCE_FILES ${CMAKE_CURRENT_SOURCE_DIR}/data/resources/${icon})
endforeach()
string(APPEND APP_GRESOURCE "  </gresource>\n</gresources>\n")
file(CONFIGURE OUTPUT ${APP_DATA}/beresta.gresource.xml CONTENT "${APP_GRESOURCE}")
add_custom_command(
  OUTPUT ${APP_DATA}/resources.c
  COMMAND ${GLIB_COMPILE_RESOURCES} --generate-source --target=${APP_DATA}/resources.c
          --sourcedir=${CMAKE_CURRENT_SOURCE_DIR}/data/resources ${APP_DATA}/beresta.gresource.xml
  DEPENDS ${APP_DATA}/beresta.gresource.xml ${APP_RESOURCE_FILES}
  VERBATIM)


# ==== settings schemas, compiled next to the binary for a run from the build tree ====

file(GLOB APP_SCHEMAS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/data/*.gschema.xml)
set(APP_SCHEMA_STAMPS)
foreach(schema ${APP_SCHEMAS})
  get_filename_component(name ${schema} NAME)
  add_custom_command(OUTPUT ${APP_DATA}/${name} COMMAND ${CMAKE_COMMAND} -E copy ${schema} ${APP_DATA}/${name} DEPENDS ${schema})
  list(APPEND APP_SCHEMA_STAMPS ${APP_DATA}/${name})
endforeach()
add_custom_command(
  OUTPUT ${APP_DATA}/gschemas.compiled
  COMMAND ${GLIB_COMPILE_SCHEMAS} --strict ${APP_DATA}
  DEPENDS ${APP_SCHEMA_STAMPS}
  VERBATIM)


# ==== translations: po/uk.po is made from the macOS app's tables (docs/ui.md §8.1) ====

file(GLOB_RECURSE APP_SOURCES CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/src/*.c ${CMAKE_CURRENT_SOURCE_DIR}/src/*.h)
file(GLOB APP_STRINGS CONFIGURE_DEPENDS ${PROJECT_SOURCE_DIR}/apps/macos/Beresta/Resources/*.lproj/*.strings*
  ${PROJECT_SOURCE_DIR}/apps/apple/Resources/*.lproj/*.strings*
  ${CMAKE_CURRENT_SOURCE_DIR}/po/uk/*.strings)
set(APP_PO_TOOL ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/po/strings2po.py --xgettext ${XGETTEXT}
  --sources ${CMAKE_CURRENT_SOURCE_DIR}/src --apple ${PROJECT_SOURCE_DIR}/apps/macos/Beresta/Resources
  --apple ${PROJECT_SOURCE_DIR}/apps/apple/Resources
  --linux ${CMAKE_CURRENT_SOURCE_DIR}/po/uk)
add_custom_command(
  OUTPUT ${CMAKE_CURRENT_BINARY_DIR}/po/uk.po
  COMMAND ${APP_PO_TOOL} --out ${CMAKE_CURRENT_BINARY_DIR}/po/uk.po
  DEPENDS ${APP_SOURCES} ${APP_STRINGS} ${CMAKE_CURRENT_SOURCE_DIR}/po/strings2po.py
  VERBATIM)
add_custom_command(
  OUTPUT ${APP_LOCALE}/uk/LC_MESSAGES/beresta.mo
  COMMAND ${CMAKE_COMMAND} -E make_directory ${APP_LOCALE}/uk/LC_MESSAGES
  COMMAND ${MSGFMT} --check -o ${APP_LOCALE}/uk/LC_MESSAGES/beresta.mo ${CMAKE_CURRENT_BINARY_DIR}/po/uk.po
  DEPENDS ${CMAKE_CURRENT_BINARY_DIR}/po/uk.po
  VERBATIM)
add_custom_target(beresta_data ALL DEPENDS ${APP_DATA}/gschemas.compiled ${APP_LOCALE}/uk/LC_MESSAGES/beresta.mo)


# ==== the app ====

# GLib's headers trip -Wpedantic (function pointer casts), so the app has its own warnings
set(APP_WARNINGS -Wall -Wextra -Wshadow -Wstrict-prototypes -Wmissing-prototypes -Wno-unused-parameter
  -Wno-missing-field-initializers)
if(BRS_WERROR)
  list(APPEND APP_WARNINGS -Werror)
endif()

list(FILTER APP_SOURCES INCLUDE REGEX "\\.c$")
list(REMOVE_ITEM APP_SOURCES ${CMAKE_CURRENT_SOURCE_DIR}/src/main.c)
add_library(beresta_app STATIC ${APP_SOURCES})
target_include_directories(beresta_app PUBLIC ${CMAKE_CURRENT_SOURCE_DIR}/src)
target_compile_options(beresta_app PRIVATE ${APP_WARNINGS})
target_compile_definitions(beresta_app PUBLIC
  GETTEXT_PACKAGE="beresta"
  BERESTA_APP_ID="${APP_ID}"
  BERESTA_VERSION="${PROJECT_VERSION}"
  BERESTA_LOCALEDIR="${CMAKE_INSTALL_FULL_LOCALEDIR}"
  BERESTA_BUILD_DATADIR="${APP_DATA}"
  BERESTA_BUILD_LOCALEDIR="${APP_LOCALE}"
  BERESTA_SOURCE_ICONDIR="${CMAKE_CURRENT_SOURCE_DIR}/data/icons"
  GDK_VERSION_MIN_REQUIRED=GDK_VERSION_4_16
  ADW_VERSION_MIN_REQUIRED=ADW_VERSION_1_7)
target_link_libraries(beresta_app PUBLIC brs_api PkgConfig::GTKAPP m)
if(SPELLING_FOUND)
  target_link_libraries(beresta_app PUBLIC PkgConfig::SPELLING)
  target_compile_definitions(beresta_app PUBLIC BERESTA_HAVE_SPELLING=1)
endif()
if(ZBAR_FOUND)
  target_link_libraries(beresta_app PUBLIC PkgConfig::ZBAR)
  target_compile_definitions(beresta_app PUBLIC BERESTA_HAVE_ZBAR=1)
endif()
add_dependencies(beresta_app beresta_data)

# the resources register themselves (a constructor): an object library linked into the program
# and every test, as the linker would leave them out of a static library nothing calls into
add_library(beresta_resources OBJECT ${APP_DATA}/resources.c)
target_link_libraries(beresta_resources PRIVATE PkgConfig::GTKAPP)
add_executable(beresta-gtk src/main.c $<TARGET_OBJECTS:beresta_resources>)
target_compile_options(beresta-gtk PRIVATE ${APP_WARNINGS})
target_link_libraries(beresta-gtk PRIVATE beresta_app)


# ==== the bench (apps/linux/bench.sh builds and runs it; docs/design.md §14) ====

add_executable(beresta-bench EXCLUDE_FROM_ALL tests/bench.c $<TARGET_OBJECTS:beresta_resources>)
target_compile_options(beresta-bench PRIVATE ${APP_WARNINGS} -Wno-missing-prototypes)
target_link_libraries(beresta-bench PRIVATE beresta_app)


# ==== tests: GTest programs on a display of their own (tests/headless.sh; docs/design.md §14) ====

if(BRS_TESTS)
  # Xvfb, or a headless Wayland compositor where there is no X server
  find_program(XVFB Xvfb)
  find_program(SWAY sway)
  # GTK leaks by design at exit (caches, the display): LeakSanitizer would only list those
  set(APP_TEST_ENV
    "GSETTINGS_BACKEND=memory" "GSETTINGS_SCHEMA_DIR=${APP_DATA}" "BERESTA_LOCALEDIR=${APP_LOCALE}"
    "GTK_A11Y=none" "NO_AT_BRIDGE=1" "ASAN_OPTIONS=detect_leaks=0" "LANGUAGE=en" "LC_ALL=C.UTF-8")
  file(GLOB APP_TESTS CONFIGURE_DEPENDS ${CMAKE_CURRENT_SOURCE_DIR}/tests/test_*.c)
  foreach(test ${APP_TESTS})
    get_filename_component(name ${test} NAME_WE)
    add_executable(app_${name} ${test} $<TARGET_OBJECTS:beresta_resources>)
    target_compile_options(app_${name} PRIVATE ${APP_WARNINGS} -Wno-missing-prototypes)
    target_include_directories(app_${name} PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/tests)
    target_link_libraries(app_${name} PRIVATE beresta_app)
    if(XVFB OR SWAY)
      add_test(NAME app_${name} COMMAND ${CMAKE_CURRENT_SOURCE_DIR}/tests/headless.sh $<TARGET_FILE:app_${name}>)
    else()
      add_test(NAME app_${name} COMMAND app_${name})
    endif()
    set_tests_properties(app_${name} PROPERTIES ENVIRONMENT "${APP_TEST_ENV}" TIMEOUT 120)
  endforeach()
  # every string of the app has its Ukrainian translation
  add_test(NAME app_po_complete COMMAND ${APP_PO_TOOL} --check --out ${CMAKE_CURRENT_BINARY_DIR}/po/check.po)
endif()


# ==== install ====

install(TARGETS beresta-gtk RUNTIME DESTINATION ${CMAKE_INSTALL_BINDIR})
install(FILES ${APP_SCHEMAS} DESTINATION ${CMAKE_INSTALL_DATADIR}/glib-2.0/schemas)
install(FILES ${APP_LOCALE}/uk/LC_MESSAGES/beresta.mo DESTINATION ${CMAKE_INSTALL_LOCALEDIR}/uk/LC_MESSAGES)
install(FILES data/${APP_ID}.desktop DESTINATION ${CMAKE_INSTALL_DATADIR}/applications)
install(FILES data/${APP_ID}.metainfo.xml DESTINATION ${CMAKE_INSTALL_DATADIR}/metainfo)
install(DIRECTORY data/icons/hicolor DESTINATION ${CMAKE_INSTALL_DATADIR}/icons)
# the prefix as installed (cmake --install --prefix), not as configured
install(CODE "execute_process(COMMAND ${GLIB_COMPILE_SCHEMAS} \"\$ENV{DESTDIR}\${CMAKE_INSTALL_PREFIX}/${CMAKE_INSTALL_DATADIR}/glib-2.0/schemas\")")
