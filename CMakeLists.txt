cmake_minimum_required(VERSION 3.19)
project(AudioOS LANGUAGES C CXX)

set(CMAKE_MODULE_PATH ${CMAKE_MODULE_PATH} "${CMAKE_CURRENT_SOURCE_DIR}/cmake_modules/")

# Enable C++20
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)

# Use static runtime for MSVC
if(MSVC)
    add_compile_options(/W4 /Zc:preprocessor)
    set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")
endif()

# Find USB HID dependency
find_package(hidapi REQUIRED)

# Collect and compile the HeadsetControl library files
file(GLOB_RECURSE LIB_SOURCES "lib/*.cpp")
file(GLOB_RECURSE LIB_HEADERS "lib/*.hpp" "lib/*.h")
add_library(headsetcontrol_lib STATIC ${LIB_SOURCES} ${LIB_HEADERS})
target_include_directories(headsetcontrol_lib PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/lib
    ${CMAKE_CURRENT_SOURCE_DIR}/lib/devices
    ${HIDAPI_INCLUDE_DIRS}
)
target_link_libraries(headsetcontrol_lib PUBLIC ${HIDAPI_LIBRARIES})

# Application Icon resources
set(WIN_RESOURCES ${CMAKE_CURRENT_SOURCE_DIR}/assets/headsetcontrol.rc)
set(CMAKE_RC_FLAGS "${CMAKE_RC_FLAGS} -I${CMAKE_CURRENT_SOURCE_DIR}/assets")

# AudioOS Executable
add_executable(audio_os src/audio_os_tray.cpp ${WIN_RESOURCES})
target_link_libraries(audio_os PRIVATE headsetcontrol_lib setupapi shell32 ole32 uuid)
set_target_properties(audio_os PROPERTIES WIN32_EXECUTABLE TRUE)
