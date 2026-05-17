add_executable(memguard_tests test_memguard.cpp)
target_link_libraries(memguard_tests PRIVATE memguard)
add_test(NAME memguard_tests COMMAND memguard_tests)
