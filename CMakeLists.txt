cmake_minimum_required(VERSION 3.22)
project(NexusCore VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

add_library(nexus_core STATIC src/version.cpp)
target_include_directories(nexus_core PUBLIC include)
target_compile_definitions(nexus_core PRIVATE NEXUS_VERSION="${PROJECT_VERSION}")

add_executable(nexus-core apps/main.cpp)
target_link_libraries(nexus-core PRIVATE nexus_core)
