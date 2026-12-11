cmake_minimum_required(VERSION 3.20)
project(flame_backend LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

find_package(Boost 1.74 REQUIRED COMPONENTS system)
find_package(OpenSSL REQUIRED)
find_package(CURL REQUIRED)
find_package(PostgreSQL REQUIRED)
find_package(PkgConfig REQUIRED)
pkg_check_modules(PQXX REQUIRED libpqxx)

add_executable(flame-api src-cpp/main.cpp)
target_include_directories(flame-api PRIVATE ${PQXX_INCLUDE_DIRS})
target_link_directories(flame-api PRIVATE ${PQXX_LIBRARY_DIRS})
target_link_libraries(flame-api PRIVATE Boost::system OpenSSL::Crypto CURL::libcurl PostgreSQL::PostgreSQL ${PQXX_LIBRARIES})
target_compile_options(flame-api PRIVATE -Wall -Wextra -Wpedantic)
