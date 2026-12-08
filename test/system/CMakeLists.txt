# Public-API GoogleTest system tests using the distributed TIFF corpus.
add_executable(system_tiff_corpus test_tiff_corpus.cpp test_corpus_reference.cpp)
target_link_libraries(system_tiff_corpus PRIVATE tiff GTest::gtest_main)
set_target_properties(system_tiff_corpus PROPERTIES
                      CXX_STANDARD 20 CXX_STANDARD_REQUIRED ON UNITY_BUILD OFF)
target_compile_definitions(system_tiff_corpus PRIVATE
    TIFFTEST_CORPUS_DIR="${CMAKE_CURRENT_SOURCE_DIR}/../images/corpus")
# 16-bit lossless JPEG: libjpeg-turbo >= 3.0
if(HAVE_JPEGTURBO_LOSSLESS_16)
  target_compile_definitions(system_tiff_corpus PRIVATE TIFFTEST_HAVE_JPEG16)
endif()
if(CMAKE_CXX_COMPILER_ID STREQUAL "GNU" OR
   CMAKE_CXX_COMPILER_ID MATCHES "Clang")
  target_compile_options(system_tiff_corpus PRIVATE -Wall)
  if(extra-warnings)
    target_compile_options(system_tiff_corpus PRIVATE -Wextra)
  endif()
  if(fatal-warnings)
    target_compile_options(system_tiff_corpus PRIVATE -Werror)
  endif()
endif()

add_test(NAME system_tiff_corpus
         COMMAND system_tiff_corpus --gtest_filter=-ExtendedTiffCorpus.*)
set_tests_properties(system_tiff_corpus PROPERTIES LABELS "system;corpus")
if(WIN32)
  string(REPLACE ";" "\\;" tiff_corpus_path_rest "$ENV{PATH}")
  set_tests_properties(system_tiff_corpus PROPERTIES ENVIRONMENT
      "PATH=$<TARGET_FILE_DIR:tiff>\\;${tiff_corpus_path_rest}")
elseif(CYGWIN)
  set_tests_properties(system_tiff_corpus PROPERTIES ENVIRONMENT
      "PATH=$<TARGET_FILE_DIR:tiff>:$ENV{PATH}")
endif()
