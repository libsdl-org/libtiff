# Documentation: Sphinx manual and Doxygen library reference.

# Doxygen library reference and Sphinx manual. The Doxygen reference is
# configured first so the Sphinx local link check can depend on it.
add_subdirectory(doxygen)
add_subdirectory(sphinx)

# Top-level documentation files, as installed by the Autotools build.
if(tiff-install)
  install(FILES
          "${PROJECT_SOURCE_DIR}/ChangeLog"
          "${PROJECT_SOURCE_DIR}/LICENSE.md"
          "${PROJECT_SOURCE_DIR}/README.md"
          "${PROJECT_SOURCE_DIR}/RELEASE-DATE"
          "${PROJECT_SOURCE_DIR}/TODO"
          "${PROJECT_SOURCE_DIR}/VERSION"
          DESTINATION "${CMAKE_INSTALL_DOCDIR}"
          COMPONENT "runtime")
endif()
