cmake_minimum_required(VERSION 3.29)
project(AsyncLoop)

set(CMAKE_CXX_STANDARD 26)

add_executable(AsyncLoop
        main.cpp
        #        server.cpp
        #        http-client.cpp
        deps/llhttp/src/llhttp.c deps/llhttp/src/api.c deps/llhttp/src/http.c)

include_directories(deps/llhttp/include)

target_link_libraries(AsyncLoop ws2_32)
