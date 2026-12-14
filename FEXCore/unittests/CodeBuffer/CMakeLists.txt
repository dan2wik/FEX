# Code buffer manager tests link the FEXCore library because the manager is not part of FEXCore_Base.
add_executable(FEXCore_Tests_CodeBufferManager CodeBufferManager.cpp)
target_link_libraries(FEXCore_Tests_CodeBufferManager PRIVATE FEXCore FEXCore_Base fmt::fmt vixl::vixl Catch2::Catch2WithMain JemallocLibs)
target_include_directories(FEXCore_Tests_CodeBufferManager PRIVATE "${CMAKE_CURRENT_SOURCE_DIR}/../../Source/" "${CMAKE_CURRENT_SOURCE_DIR}/../../include/")
set_target_properties(FEXCore_Tests_CodeBufferManager PROPERTIES RUNTIME_OUTPUT_DIRECTORY "${CMAKE_BINARY_DIR}/FEXCore_Tests")
catch_discover_tests(FEXCore_Tests_CodeBufferManager TEST_SUFFIX ".CodeBufferManager.FEXCore_Tests")
