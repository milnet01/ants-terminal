# ANTS-6286 — stops ctest when a gtest bundle's saved test list is cut short.
#
# CMake writes build/<bundle>_<hash>_tests.cmake in chunks. A ctest stopped
# part-way (or still writing beside this one) leaves the first chunks. That
# file is newer than the bundle, so every later ctest loads it as complete and
# reports "100% tests passed" without the missing tests.
#
# The list's last line sets <bundle>_TESTS, so an undefined one means the list
# did not reach its end. CTest includes this file after every bundle's list.
#
# In: ANTS_TEST_BUNDLES (bundle targets), ANTS_TEST_BUNDLE_DIR (their folder).
# A bundle not built has no list; ctest reports it as <bundle>_NOT_BUILT.
foreach(bundle IN LISTS ANTS_TEST_BUNDLES)
    if(EXISTS "${ANTS_TEST_BUNDLE_DIR}/${bundle}" AND NOT DEFINED ${bundle}_TESTS)
        message(FATAL_ERROR
            "${bundle}: its saved test list is cut short, so this run would skip tests.\n"
            "If another ctest is using this build folder, let it finish and run again.\n"
            "Otherwise delete ${ANTS_TEST_BUNDLE_DIR}/${bundle}_*_tests.cmake and run again.")
    endif()
endforeach()
