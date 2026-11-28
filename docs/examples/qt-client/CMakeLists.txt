# A small solwindd client in C++ with QtDBus. Build: cmake -S . -B build && cmake --build build && ./build/solwind-qt-client
cmake_minimum_required(VERSION 3.21)
project(solwind-qt-client LANGUAGES CXX)
set(CMAKE_CXX_STANDARD 17)
set(CMAKE_AUTOMOC ON)
find_package(Qt6 REQUIRED COMPONENTS Core DBus)
add_executable(solwind-qt-client main.cpp)
target_link_libraries(solwind-qt-client PRIVATE Qt6::Core Qt6::DBus)
