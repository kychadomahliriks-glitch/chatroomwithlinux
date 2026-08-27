cmake_minimum_required(VERSION 3.16)

project(Project97 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Threads REQUIRED)

add_executable(Project97 Project97/FileName.cpp)
target_link_libraries(Project97 PRIVATE Threads::Threads)

if(MSVC)
    target_compile_options(Project97 PRIVATE /W4)
else()
    target_compile_options(Project97 PRIVATE -Wall -Wextra -Wpedantic)
endif()

if(WIN32)
    target_link_libraries(Project97 PRIVATE ws2_32 winhttp)
else()
    find_package(CURL REQUIRED)
    target_link_libraries(Project97 PRIVATE CURL::libcurl)
endif()

# 程序按“可执行文件所在目录”寻找网页，因此构建后自动复制前端文件。
foreach(web_file index.html forum.html admin.html)
    add_custom_command(TARGET Project97 POST_BUILD
        COMMAND ${CMAKE_COMMAND} -E copy_if_different
                ${CMAKE_CURRENT_SOURCE_DIR}/${web_file}
                $<TARGET_FILE_DIR:Project97>/${web_file})
endforeach()

install(TARGETS Project97 RUNTIME DESTINATION .)
install(FILES index.html forum.html admin.html DESTINATION .)
