add_executable(vulp-lsp Server.cpp Document.cpp Features.cpp)
target_link_libraries(vulp-lsp PRIVATE vulp_frontend)
target_compile_options(vulp-lsp PRIVATE ${VULP_WARNINGS})
install(TARGETS vulp-lsp RUNTIME DESTINATION bin COMPONENT vulp-editor)

if(MSVC)
    # Match the compiler's stack reservation for deeply nested programs.
    target_link_options(vulp-lsp PRIVATE /STACK:1073741824)
else()
    find_package(Threads REQUIRED)
    target_link_libraries(vulp-lsp PRIVATE Threads::Threads)
endif()

if(Python3_Interpreter_FOUND)
    add_test(NAME lsp COMMAND ${Python3_EXECUTABLE} ${CMAKE_CURRENT_SOURCE_DIR}/test_lsp.py $<TARGET_FILE:vulp-lsp>)
    set_tests_properties(lsp PROPERTIES TIMEOUT 20)
endif()
