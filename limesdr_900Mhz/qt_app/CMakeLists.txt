cmake_minimum_required(VERSION 3.20)
project(LimeTV900 LANGUAGES CXX C)

# -----------------------------------------------------------------------------
# Static LimeSuite built directly against FTDI WinUSB D3XX (FTD3XXWU)
# -----------------------------------------------------------------------------
set(BUILD_SHARED_LIBS OFF CACHE BOOL "" FORCE)
set(ENABLE_NEW_GAIN_BEHAVIOUR ON CACHE BOOL "" FORCE)
set(ENABLE_GUI OFF CACHE BOOL "" FORCE)
set(ENABLE_SOAPY_LMS7 OFF CACHE BOOL "" FORCE)
set(ENABLE_DESKTOP OFF CACHE BOOL "" FORCE)
set(ENABLE_OCTAVE OFF CACHE BOOL "" FORCE)
set(ENABLE_QUICKTEST OFF CACHE BOOL "" FORCE)
set(ENABLE_MCU_TESTBENCH OFF CACHE BOOL "" FORCE)
set(ENABLE_LIME_UTIL OFF CACHE BOOL "" FORCE)
set(ENABLE_EXAMPLES OFF CACHE BOOL "" FORCE)
set(ENABLE_LIMERFE OFF CACHE BOOL "" FORCE)
set(ENABLE_FX3 OFF CACHE BOOL "" FORCE)
set(ENABLE_STREAM_UNITE OFF CACHE BOOL "" FORCE)
set(ENABLE_EVB7COM OFF CACHE BOOL "" FORCE)
set(ENABLE_XILLYBUS OFF CACHE BOOL "" FORCE)
set(ENABLE_SPI OFF CACHE BOOL "" FORCE)
set(ENABLE_FTDI ON CACHE BOOL "" FORCE)
set(ENABLE_HEADERS OFF CACHE BOOL "" FORCE)
set(FTD3XX_WU_DIR "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ftd3xx" CACHE PATH "" FORCE)

add_subdirectory(third_party/LimeSuite EXCLUDE_FROM_ALL)

# MSVC 14.5+ no longer transitively pulls full <chrono> via <thread>/<mutex>
if(MSVC)
    target_compile_options(LimeSuite PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/FIchrono>)
endif()

# -----------------------------------------------------------------------------
# Qt 6 Widgets Application (Zero FFmpeg dependency — uses Windows Media Foundation)
# -----------------------------------------------------------------------------
set(CMAKE_AUTOMOC ON)
set(CMAKE_AUTORCC ON)
set(CMAKE_AUTOUIC ON)
find_package(Qt6 REQUIRED COMPONENTS Widgets)

add_executable(LimeTV900 WIN32
    src/main.cpp
    src/TuningConfig.h
    src/MediaDecoder.h
    src/MediaDecoder.cpp
    src/RfModulator.h
    src/RfModulator.cpp
    src/LimeTxEngine.h
    src/LimeTxEngine.cpp
    src/MainWindow.h
    src/MainWindow.cpp
    resources.qrc
    app_icon.rc
)

target_compile_features(LimeTV900 PRIVATE cxx_std_17)

target_link_libraries(LimeTV900 PRIVATE
    Qt6::Widgets
    LimeSuite
    mfplat
    mfreadwrite
    mfuuid
    mf
    ole32
    propsys
    winusb
    setupapi
)

# Copy FTD3XXWU.dll right next to LimeTV900.exe after every build
add_custom_command(TARGET LimeTV900 POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        "${CMAKE_CURRENT_SOURCE_DIR}/third_party/ftd3xx/FTD3XXWU.dll"
        "$<TARGET_FILE_DIR:LimeTV900>/FTD3XXWU.dll"
)
