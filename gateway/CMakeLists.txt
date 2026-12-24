cmake_minimum_required(VERSION 3.10)
project(gateway)

set(CMAKE_CXX_STANDARD 17)
set(CMAKE_CXX_STANDARD_REQUIRED ON)

# 设置编译选项
set(CMAKE_CXX_FLAGS "${CMAKE_CXX_FLAGS} -Wall -Wextra -O2")

# 包含头文件目录
set(CHAT_PAGE "${CMAKE_CURRENT_SOURCE_DIR}/../web/index.html")
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CHAT_PAGE}")
file(READ "${CHAT_PAGE}" CHAT_HTML)
configure_file(web_page.h.in web_page.h @ONLY)
include_directories(include "${CMAKE_CURRENT_BINARY_DIR}")

# 查找依赖库
find_package(OpenSSL REQUIRED)
find_package(Threads REQUIRED)
find_package(Protobuf REQUIRED)
protobuf_generate_cpp(ROUTE_SOURCES ROUTE_HEADERS proto/route.proto)
add_library(route_wire STATIC ${ROUTE_SOURCES} ${ROUTE_HEADERS})
target_link_libraries(route_wire PUBLIC protobuf::libprotobuf-lite)


# 检查 hiredis 库
find_library(HIREDIS_LIBRARY hiredis)
if(NOT HIREDIS_LIBRARY)
    message(FATAL_ERROR "hiredis library not found. Please install libhiredis-dev.")
endif()

# 源文件
set(SOURCES
    src/main.cpp
    src/WebSocket.cpp
    src/RouteClient.cpp
    src/ChatRoom.cpp
)

# 构建可执行文件
add_library(route_core STATIC src/RedisClient.cpp src/RouteService.cpp)
target_link_libraries(route_core PUBLIC route_wire ${HIREDIS_LIBRARY})
add_executable(dais-router src/router_main.cpp)
target_link_libraries(dais-router PRIVATE route_core)
add_executable(gateway ${SOURCES})

# 链接依赖库
target_link_libraries(gateway
    route_core
    OpenSSL::SSL
    OpenSSL::Crypto
    Threads::Threads
)

# 安装规则
install(TARGETS gateway dais-router DESTINATION bin)
