cmake_minimum_required(VERSION 3.24)
project(st2110 VERSION 0.1.0 LANGUAGES CXX)

set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)

option(ST2110_BUILD_TESTS "Unit-Tests bauen" ON)
option(ST2110_REQUIRE_MTL "Abbrechen, wenn MTL (pkg-config mtl) fehlt" OFF)
option(ST2110_DEV_WEBUI "Web-Oberfläche aus dem Quellordner laden" OFF)

include(cmake/Dependencies.cmake)

add_compile_options(-Wall -Wextra -Wpedantic)

# Kern ohne MTL: Optionen, Auswertung, JSON-Ausgabe (auch ohne Karte testbar).
add_library(st2110_core STATIC
    src/core/AncAnalyzer.cpp
    src/core/AudioFormat.cpp
    src/core/AudioPacketAnalyzer.cpp
    src/core/DnsSd.cpp
    src/core/FrameRate.cpp
    src/core/Histogram.cpp
    src/core/JpegXs.cpp
    src/core/JxsAnalyzer.cpp
    src/core/HbrmtAnalyzer.cpp
    src/core/FlowMonitor.cpp
    src/core/FlowTable.cpp
    src/core/MonitorHub.cpp
    src/core/NdiAnalyzer.cpp
    src/core/NmosApi.cpp
    src/core/NmosRegistrar.cpp
    src/core/RegistryDirectory.cpp
    src/core/NetworkInfo.cpp
    src/core/PacketParser.cpp
    src/core/Colorimetry.cpp
    src/core/VideoScope.cpp
    src/core/ScopeMonitor.cpp
    src/core/LevelCheck.cpp
    src/core/LevelCheckPool.cpp
    src/core/FrameCheck.cpp
    src/core/PixelFormat.cpp
    src/core/Preview.cpp
    src/core/Options.cpp
    src/core/PtpMonitor.cpp
    src/core/Report.cpp
    src/core/SapDirectory.cpp
    src/core/SdpWriter.cpp
    src/core/Sdp.cpp
    src/core/SyntheticSender.cpp
    src/core/SystemInfo.cpp
    src/core/System10.cpp
    src/core/TestSender.cpp
    src/core/TestSignal.cpp
    src/core/TimeSeries.cpp
    src/core/TimingStats.cpp
    src/core/Uuid.cpp
    src/core/VideoPacketAnalyzer.cpp
    src/core/VideoTimingModel.cpp
)
target_include_directories(st2110_core PUBLIC src)
target_include_directories(st2110_core SYSTEM PRIVATE ${stb_SOURCE_DIR})
target_link_libraries(st2110_core PUBLIC nlohmann_json::nlohmann_json)

# Messprogramm: Demo und Web-Oberfläche immer, Empfang über MTL nur, wenn MTL gefunden wird
# (installiert über scripts/install-mtl.sh, mit dem Paket-Rückruf aus patches/mtl/).
find_package(Threads REQUIRED)
find_package(PkgConfig QUIET)
if(PkgConfig_FOUND)
    pkg_check_modules(MTL IMPORTED_TARGET mtl)
    pkg_check_modules(SVTJXS IMPORTED_TARGET SvtJpegxs)
endif()

add_executable(st2110-monitor
    src/app/main.cpp
    src/demo/DemoNdiStream.cpp
    src/demo/DemoSource.cpp
    src/demo/DemoSystemProbe.cpp
    src/discovery/Discovery.cpp
    src/ndi/NdiSource.cpp
    src/nmos/MdnsBrowser.cpp
    src/nmos/MdnsResponder.cpp
    src/nmos/NmosServer.cpp
    src/web/WebServer.cpp
)
target_link_libraries(st2110-monitor PRIVATE st2110_core httplib::httplib Threads::Threads)
if(ST2110_DEV_WEBUI)
    # Entwicklung: Oberfläche direkt aus dem Quellordner (Änderungen ohne Neubau sichtbar).
    set(ST2110_WEBUI_PATH "${CMAKE_SOURCE_DIR}/webui")
else()
    set(ST2110_WEBUI_PATH "${CMAKE_INSTALL_PREFIX}/share/st2110/webui")
endif()
target_compile_definitions(st2110-monitor PRIVATE
    ST2110_WEBUI_DIR="${ST2110_WEBUI_PATH}"
    ST2110_VERSION="${PROJECT_VERSION}")

if(MTL_FOUND)
    message(STATUS "MTL ${MTL_VERSION} gefunden: Empfang über MTL wird gebaut")
    target_sources(st2110-monitor PRIVATE src/mtl/MtlSource.cpp)
    target_link_libraries(st2110-monitor PRIVATE PkgConfig::MTL)
    target_compile_definitions(st2110-monitor PRIVATE ST2110_WITH_MTL)
    # NDI SDK 6 (optional): Header und Bibliothek aus NDI_SDK_DIR oder dem Systempfad
    set(NDI_SDK_DIR "$ENV{NDI_SDK_DIR}" CACHE PATH "Ordner des NDI SDK 6 (enthält include/ und lib/)")
    find_path(NDI_INCLUDE_DIR Processing.NDI.Lib.h
        HINTS "${NDI_SDK_DIR}/include" /usr/local/include/ndi /usr/include/ndi /usr/local/include /usr/include)
    find_library(NDI_LIBRARY NAMES ndi libndi.so.6
        HINTS "${NDI_SDK_DIR}/lib/x86_64-linux-gnu" "${NDI_SDK_DIR}/lib" /usr/local/lib /usr/lib/x86_64-linux-gnu /usr/lib)
    if(NDI_INCLUDE_DIR AND NDI_LIBRARY)
        message(STATUS "NDI SDK gefunden: ${NDI_LIBRARY} (NDI-Empfang und -Testsender werden gebaut)")
        target_compile_definitions(st2110-monitor PRIVATE ST2110_WITH_NDI)
        target_include_directories(st2110-monitor SYSTEM PRIVATE "${NDI_INCLUDE_DIR}")
        target_link_libraries(st2110-monitor PRIVATE "${NDI_LIBRARY}")
    else()
        message(STATUS "NDI SDK nicht gefunden (NDI_SDK_DIR setzen, scripts/install-ndi-sdk.sh): kein NDI")
    endif()
    if(SVTJXS_FOUND)
        message(STATUS "SVT-JPEG-XS ${SVTJXS_VERSION} gefunden: JPEG-XS-Testsender wird gebaut")
        target_sources(st2110-monitor PRIVATE src/jxs/JxsEncoder.cpp src/jxs/JxsDecoder.cpp)
        target_link_libraries(st2110-monitor PRIVATE PkgConfig::SVTJXS)
        target_compile_definitions(st2110-monitor PRIVATE ST2110_WITH_SVT_JPEGXS)
        target_include_directories(st2110-monitor PRIVATE src)
    else()
        message(STATUS "SVT-JPEG-XS nicht gefunden (pkg-config SvtJpegxs): kein JPEG-XS-Testsender (scripts/install-svt-jpegxs.sh)")
    endif()
elseif(ST2110_REQUIRE_MTL)
    message(FATAL_ERROR "MTL nicht gefunden (pkg-config mtl). PKG_CONFIG_PATH prüfen oder scripts/install-mtl.sh ausführen.")
else()
    message(WARNING "MTL nicht gefunden (pkg-config mtl): st2110-monitor kann nur --demo.")
endif()

install(TARGETS st2110-monitor RUNTIME DESTINATION bin)
install(DIRECTORY webui/ DESTINATION share/st2110/webui)

if(ST2110_BUILD_TESTS)
    enable_testing()
    add_subdirectory(tests)
endif()
