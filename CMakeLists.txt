cmake_minimum_required(VERSION 3.22)
project(playrx C CXX)
set(CMAKE_CXX_STANDARD 20)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
if(NOT CMAKE_BUILD_TYPE)
  set(CMAKE_BUILD_TYPE Release)
endif()
# Play RX builds on:
#   Windows  MSYS2 UCRT64 (README.md)                    PlayRX.exe, PlayRX_sim.exe, PlayLeagueCam.dll
#   macOS    Apple silicon, Homebrew (docs/INSTALL-MAC.md) "Play RX.app" (scripts/build-mac.sh does all of it)
#   Linux    Debian / Ubuntu / Raspberry Pi OS (docs/INSTALL-LINUX.md)   play-rx, headless (scripts/install-linux.sh)

set(COMPAT_DIR ${CMAKE_CURRENT_SOURCE_DIR}/src/platform/compat)  # <sys/resource.h> for kepyur's radio on Windows

# the release number shown in the window title and the UI: the VERSION file (CMake re-runs when it changes)
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/VERSION")
file(READ "${CMAKE_CURRENT_SOURCE_DIR}/VERSION" ARX_VERSION)
string(STRIP "${ARX_VERSION}" ARX_VERSION)

if(WIN32)
  # Keep <windows.h> (pulled in by libusb.h) from defining min/max and other noise.
  add_compile_definitions(NOMINMAX WIN32_LEAN_AND_MEAN)
  # The patched libusb (scripts/build-libusb.sh: WinUSB RAW_IO on request) ahead of MSYS2's, so devourer's
  # pkg_check_modules(libusb-1.0) finds it. Without it the build still works, but 40 MS/s does not stream.
  set(ARX_LIBUSB_DIR "C:/msys64/opt/arx-libusb" CACHE PATH "patched libusb install (scripts/build-libusb.sh)")
  if(EXISTS "${ARX_LIBUSB_DIR}/lib/pkgconfig/libusb-1.0.pc")
    set(ENV{PKG_CONFIG_PATH} "${ARX_LIBUSB_DIR}/lib/pkgconfig;$ENV{PKG_CONFIG_PATH}")
    set(ARX_LIBUSB_DLL "${ARX_LIBUSB_DIR}/bin/libusb-1.0.dll")
    message(STATUS "Play RX: patched libusb from ${ARX_LIBUSB_DIR}")
  else()
    get_filename_component(_mingw_bin_l "${CMAKE_CXX_COMPILER}" DIRECTORY)
    set(ARX_LIBUSB_DLL "${_mingw_bin_l}/libusb-1.0.dll")
    message(WARNING "Play RX: patched libusb not found (run scripts/build-libusb.sh): 40 MS/s will not stream")
  endif()
endif()

if(APPLE)
  enable_language(OBJCXX)
  # Homebrew's libraries (libusb, jpeg-turbo): Apple silicon /opt/homebrew, Intel /usr/local
  foreach(_brew /opt/homebrew /usr/local)
    if(EXISTS ${_brew}/lib/pkgconfig)
      set(ENV{PKG_CONFIG_PATH} "${_brew}/lib/pkgconfig:${_brew}/opt/jpeg-turbo/lib/pkgconfig:${_brew}/opt/libusb/lib/pkgconfig:$ENV{PKG_CONFIG_PATH}")
    endif()
  endforeach()
endif()

# The adapter's on-chip programs (wifi-sdr's src/fw/*.S, MIPS) come prebuilt in fw/prebuilt-fw, through fw/mips-stub.sh
# standing in for the mipsel binutils. -DARX_ASSEMBLE_FW=ON assembles them from source instead (needs
# mipsel-linux-gnu-as / ld / objcopy; pass MIPS_AS, MIPS_LD, MIPS_OBJCOPY if they are not on PATH).
option(ARX_ASSEMBLE_FW "assemble the adapter's on-chip programs with mipsel binutils instead of fw/prebuilt-fw" OFF)
if(NOT ARX_ASSEMBLE_FW)
  set(_stub ${CMAKE_CURRENT_SOURCE_DIR}/fw/mips-stub.sh)
  if(WIN32)
    find_program(ARX_SH sh REQUIRED)  # MSYS2's
    set(_mips_stub ${ARX_SH} ${_stub})
  else()
    execute_process(COMMAND chmod +x ${_stub})
    set(_mips_stub ${_stub})
  endif()
  set(MIPS_AS "${_mips_stub}" CACHE STRING "" FORCE)
  set(MIPS_LD "${_mips_stub}" CACHE STRING "" FORCE)
  set(MIPS_OBJCOPY "${_mips_stub}" CACHE STRING "" FORCE)
endif()

# kepyur's native code (with patches/ applied): the video decoder + scanner DSP (kepyur_dsp) and wifi-sdr +
# devourer + libusb (wsdrcore)
# Windows: any AVX code (vectorised loops) can spill 32-byte vectors to the stack, which MinGW's GCC doesn't keep
# 32-byte aligned (GCC bug 54412); the assembler (binutils 2.38+) makes those moves safe.
if(WIN32)
  include(CheckCXXCompilerFlag)
  check_cxx_compiler_flag("-Wa,-muse-unaligned-vector-move" ARX_UNALIGNED_VMOVE)
  if(ARX_UNALIGNED_VMOVE)
    add_compile_options(-Wa,-muse-unaligned-vector-move)
  else()
    message(WARNING "Windows: binutils older than 2.38 (no -muse-unaligned-vector-move): update MSYS2 before building")
  endif()
endif()
add_subdirectory(third_party/kepyur/native kepyur)
if(WIN32)
  foreach(t kepyur_radio kp_sim)
    if(TARGET ${t})
      target_include_directories(${t} BEFORE PRIVATE ${COMPAT_DIR})
    endif()
  endforeach()
  foreach(t kp_live kp_sim)
    if(TARGET ${t})
      target_compile_definitions(${t} PRIVATE SIGPIPE=SIGTERM)
    endif()
  endforeach()
endif()

# test signals for the simulated build (PlayRX_sim): rec/sim_*.cs16
add_executable(gen_testsignal tools/gen_testsignal.cpp)
target_compile_options(gen_testsignal PRIVATE -O2 -Wall)

# Play RX's tests: ctest --test-dir build -L playrx (kepyur's own, label kp, come along with enable_testing)
enable_testing()
add_executable(combine_tests tests/combine_tests.cpp src/radio/combine.cpp)
target_include_directories(combine_tests PRIVATE src/radio)
target_compile_options(combine_tests PRIVATE -O2 -Wall)
add_test(NAME playrx_combine COMMAND combine_tests)
set_tests_properties(playrx_combine PROPERTIES LABELS playrx)
# stderr_log.h (the radio libraries' lines into radio-log.txt, stamped): on Windows the real thing; elsewhere its
# reader, with tests/stderr_log/fake standing in for <windows.h> and <io.h> (after the system's own headers)
if(WIN32)
  add_executable(stderr_log_tests tests/stderr_log/windows_test.cpp)
else()
  add_executable(stderr_log_tests tests/stderr_log/reader_test.cpp)
  target_compile_options(stderr_log_tests PRIVATE -idirafter ${CMAKE_CURRENT_SOURCE_DIR}/tests/stderr_log/fake)
endif()
target_include_directories(stderr_log_tests PRIVATE src/platform)
target_compile_options(stderr_log_tests PRIVATE -O2 -Wall)
add_test(NAME playrx_stderr_log COMMAND stderr_log_tests)
set_tests_properties(playrx_stderr_log PROPERTIES LABELS playrx)

if(NOT TARGET wsdrcore)
  message(FATAL_ERROR "wsdrcore missing: run scripts/prepare-source.sh (README.md, Build from source)")
endif()

# The 8812BU stream's bank loop (wifi-sdr's src/stream88xx.cpp, with Play RX's patches on) fed by a fake chip
# (tests/stream_bench): late banks, lost trailers, short and overwritten banks, the chip's skips, refused and timed-out
# gain transfers, at 20 and 40 MS/s. stream88xx.cpp is compiled from a copy beside nothing else of wifi-sdr's, so
# its own #include "..." find the fakes in tests/stream_bench first (session.h, bulkin88xx.h, stream8822b.h).
set(_wsdr_src ${CMAKE_CURRENT_SOURCE_DIR}/third_party/kepyur/third_party/wifi-sdr/src)
set(_bench ${CMAKE_CURRENT_BINARY_DIR}/stream_bench_src)
add_custom_command(OUTPUT ${_bench}/stream88xx.cpp ${_bench}/stream88xx.h
                   COMMAND ${CMAKE_COMMAND} -E make_directory ${_bench}
                   COMMAND ${CMAKE_COMMAND} -E copy ${_wsdr_src}/stream88xx.cpp ${_wsdr_src}/stream88xx.h ${_bench}
                   DEPENDS ${_wsdr_src}/stream88xx.cpp ${_wsdr_src}/stream88xx.h)
find_package(PkgConfig REQUIRED)
pkg_check_modules(ARX_BENCH_USB REQUIRED IMPORTED_TARGET libusb-1.0)
add_executable(stream_bench ${_bench}/stream88xx.cpp tests/stream_bench/stubs.cpp tests/stream_bench/test.cpp)
target_include_directories(stream_bench BEFORE PRIVATE tests/stream_bench ${_bench})
target_include_directories(stream_bench PRIVATE ${_wsdr_src})
target_link_libraries(stream_bench PRIVATE PkgConfig::ARX_BENCH_USB)
target_compile_options(stream_bench PRIVATE -O1 -Wall)
add_test(NAME playrx_stream_bench COMMAND stream_bench)
set_tests_properties(playrx_stream_bench PROPERTIES LABELS playrx)

# The watchdog for real (Windows): copies of the test crash, freeze and throw; each must be started again. About
# 20 s, so labelled "slow" as well: the build scripts run the others, scripts/test/run-tests.sh runs every one.
set(PLAYRX_TEST_TARGETS combine_tests stderr_log_tests stream_bench)
if(WIN32)
  add_executable(watchdog_tests tests/watchdog_tests.cpp)
  target_include_directories(watchdog_tests PRIVATE src/platform)
  target_link_libraries(watchdog_tests PRIVATE shell32)
  target_compile_options(watchdog_tests PRIVATE -O2 -Wall)
  add_test(NAME playrx_watchdog COMMAND watchdog_tests)
  set_tests_properties(playrx_watchdog PROPERTIES LABELS "playrx;slow" TIMEOUT 120)
  list(APPEND PLAYRX_TEST_TARGETS watchdog_tests)
endif()
# every test program: cmake --build <build dir> --target playrx_tests, then ctest --test-dir <build dir> -L playrx
add_custom_target(playrx_tests DEPENDS ${PLAYRX_TEST_TARGETS})

#   PlayRX      the app: real adapters
#   PlayRX_sim  the same with virtual adapters and transmitters (src/sim), for trying it without hardware
set(SIM_SOURCES src/sim/sim_receiver.cpp src/sim/sim_adapters.cpp)

# HDZero support. OFF: an analog-only Play RX, without the HDZero decoder in it (the System setting is hidden, and feeds
# saved as HDZero load as analog).
option(PLAYRX_HDZERO "receive HDZero as well as analog" ON)
if(PLAYRX_HDZERO)
  set(ARX_HDZ_SOURCE src/radio/radio_hdz.cpp src/radio/hdz_watch.cpp src/radio/osd_draw.cpp)
  set(ARX_HDZ_LIB hdz_dsp)
else()
  set(ARX_HDZ_SOURCE src/radio/radio_hdz_off.cpp)
  set(ARX_HDZ_LIB "")
  add_compile_definitions(PLAYRX_NO_HDZERO)
  include_directories(third_party/kepyur/native/dsp/hdz)  # radio.h's types only
  message(STATUS "Play RX: without HDZero (PLAYRX_HDZERO=OFF)")
endif()

# The app's Auto gain (src/radio/gain_control.h, analog_gain.h, hdz_gain.h: fpvDROID's) against fpvDROID's own tests
add_executable(gain_tests tests/gain/gain_tests.cpp src/radio/analog_gain.cpp src/radio/gain_control.cpp)
target_include_directories(gain_tests PRIVATE src/radio tests/gain)
target_compile_options(gain_tests PRIVATE -O2 -Wall)
add_test(NAME playrx_gain COMMAND gain_tests)
set_tests_properties(playrx_gain PROPERTIES LABELS "playrx;slow" TIMEOUT 1500)  # (~6 min)
# The HDZero watch (src/radio/hdz_watch.h) fed kepyur's synthetic HDZero transmitter; the OSD with web/BTFL_000.bmp
if(PLAYRX_HDZERO)
  find_package(Threads REQUIRED)
  add_executable(hdz_watch_test tests/hdz_watch_test.cpp src/radio/hdz_watch.cpp src/radio/osd_draw.cpp src/platform/perf.cpp)
  target_include_directories(hdz_watch_test PRIVATE src/radio src/platform third_party/kepyur/native/tools)
  if(WIN32)
    target_include_directories(hdz_watch_test BEFORE PRIVATE ${COMPAT_DIR})
  endif()
  target_link_libraries(hdz_watch_test PRIVATE kepyur_dsp hdz_dsp wsdrcore Threads::Threads)
  target_compile_options(hdz_watch_test PRIVATE -O2 -Wall)
  add_test(NAME playrx_hdz_watch COMMAND hdz_watch_test ${CMAKE_CURRENT_SOURCE_DIR}/web/BTFL_000.bmp)
  set_tests_properties(playrx_hdz_watch PROPERTIES LABELS playrx TIMEOUT 300)
endif()

# The radio's sample work (unpacking the banks, the two antennas' combining) at -O3 everywhere, like kepyur_dsp:
# GCC's -O2 vectorises only loops that need no tail, and these are what keeps the DSP thread up with the stream.
set_source_files_properties(src/radio/radio.cpp src/radio/combine.cpp PROPERTIES COMPILE_OPTIONS "-O3")

# ---------------------------------------------------------------------------------------------------- Windows
if(WIN32)
  set(APP_COMMON src/app/main.cpp src/radio/radio.cpp ${ARX_HDZ_SOURCE} src/radio/gain_control.cpp src/radio/analog_gain.cpp src/platform/perf.cpp src/radio/combine.cpp
                 src/feeds/feed_server.cpp src/timing/timing.cpp src/platform/win_libusb_env.cpp src/stream/live_out.cpp
                 src/stream/rtmp.cpp src/stream/live_encoder_win.cpp src/stream/dvr_win.cpp src/vcam/vcam_writer.cpp src/lowlat/lowlat_win.cpp src/capture/capture_win.cpp
                 src/capture/net_feed.cpp)
  set(APP_INCLUDES src/capture src/vcam src/lowlat src/stream src/platform src/radio src/feeds src/sim src/timing)
  # the window: WebView2 through webview (header-only, MSYS2 mingw-w64-ucrt-x86_64-webview)
  set(APP_LIBS kepyur_dsp ${ARX_HDZ_LIB} wsdrcore user32 shell32 ws2_32 windowscodecs ole32 oleaut32 advapi32 shlwapi version bcrypt winmm
               mf mfplat mfreadwrite mfuuid uuid strmiids d3d11 dxgi setupapi cfgmgr32 powrprof)

  add_executable(PlayRX WIN32 ${APP_COMMON} src/radio/adapters.cpp)
  add_executable(PlayRX_sim WIN32 ${APP_COMMON} ${SIM_SOURCES})
  target_compile_definitions(PlayRX_sim PRIVATE ANALOGRX_SIM)
  set_source_files_properties(src/app/main.cpp PROPERTIES COMPILE_DEFINITIONS ARX_VERSION="${ARX_VERSION}")

  # the live view's JPEGs through libjpeg-turbo when MSYS2 has it (mingw-w64-ucrt-x86_64-libjpeg-turbo, linked in
  # statically: nothing more to ship), for ARX_TURBOJPEG in src/feeds/feed_server.cpp; WIC otherwise
  find_library(ARX_TURBOJPEG_LIB NAMES libturbojpeg.a)
  find_path(ARX_TURBOJPEG_INC turbojpeg.h)
  if(ARX_TURBOJPEG_LIB AND ARX_TURBOJPEG_INC)
    message(STATUS "Windows: live view JPEGs through libjpeg-turbo (${ARX_TURBOJPEG_LIB})")
  else()
    message(STATUS "Windows: live view JPEGs through WIC (libjpeg-turbo not found)")
  endif()
  get_filename_component(_mingw_bin "${CMAKE_CXX_COMPILER}" DIRECTORY)
  foreach(t PlayRX PlayRX_sim)
    if(ARX_TURBOJPEG_LIB AND ARX_TURBOJPEG_INC)
      target_compile_definitions(${t} PRIVATE ARX_TURBOJPEG)
      target_include_directories(${t} PRIVATE "${ARX_TURBOJPEG_INC}")
      target_link_libraries(${t} PRIVATE "${ARX_TURBOJPEG_LIB}")
    endif()
    target_compile_definitions(${t} PRIVATE ARX_EDITION_RX)
    target_include_directories(${t} BEFORE PRIVATE ${COMPAT_DIR} ${APP_INCLUDES})
    target_link_libraries(${t} PRIVATE ${APP_LIBS})
    target_compile_options(${t} PRIVATE -O2 -Wall -Wno-format)  # %zu: MinGW false alarm (UCRT has it)
    target_link_options(${t} PRIVATE -static-libgcc -static-libstdc++)
    # the MinGW runtime DLLs next to the app, so it starts outside the MSYS2 shell
    foreach(dll "${ARX_LIBUSB_DLL}" "${_mingw_bin}/libwinpthread-1.dll")
      add_custom_command(TARGET ${t} POST_BUILD COMMAND ${CMAKE_COMMAND} -E copy_if_different "${dll}" "$<TARGET_FILE_DIR:${t}>")
    endforeach()
  endforeach()

  # the virtual cameras ("Play RX Pilot 1" ...): a DirectShow source DLL that FPV Trackside, OBS and others load,
  # fed from the app's shared memory (src/vcam/vcam_shared.h); self-contained (no MinGW runtime DLLs). The file keeps
  # its original name, PlayLeagueCam.dll, so cameras registered by earlier installs keep working.
  add_library(PlayLeagueCam SHARED src/vcam/vcam_filter.cpp)
  set_target_properties(PlayLeagueCam PROPERTIES PREFIX "" OUTPUT_NAME PlayLeagueCam)
  target_include_directories(PlayLeagueCam PRIVATE src/vcam)
  target_compile_options(PlayLeagueCam PRIVATE -O2 -Wall)
  target_link_libraries(PlayLeagueCam PRIVATE ole32 oleaut32 uuid strmiids gdi32 user32 advapi32)
  target_link_options(PlayLeagueCam PRIVATE -static)

# ---------------------------------------------------------------------------------------------------- macOS
elseif(APPLE)
  find_package(PkgConfig REQUIRED)
  pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
  set(MAC_COMMON src/app/main.cpp src/platform/perf.cpp src/app/mac_window.mm src/radio/radio.cpp ${ARX_HDZ_SOURCE} src/radio/gain_control.cpp src/radio/analog_gain.cpp src/radio/combine.cpp
                 src/feeds/feed_server.cpp src/timing/timing.cpp src/stream/live_out.cpp src/stream/rtmp.cpp
                 src/stream/live_encoder_mac.mm src/capture/capture_stub.cpp src/capture/net_feed.cpp)
  set(MAC_INCLUDES src/capture src/stream src/platform src/app src/radio src/feeds src/sim src/timing third_party/webview)
  string(REGEX MATCH "^[0-9]+[.][0-9]+[.][0-9]+" ARX_VERSION_SHORT "${ARX_VERSION}")
  set_source_files_properties(src/app/main.cpp PROPERTIES COMPILE_DEFINITIONS ARX_VERSION="${ARX_VERSION}")
  set_source_files_properties(src/app/mac_window.mm PROPERTIES COMPILE_OPTIONS "-fobjc-arc")

  # target | app name | bundle id suffix | sources | definitions
  set(_mac_apps "PlayRX|Play RX|playrx|src/radio/adapters.cpp|ARX_EDITION_RX"
                "PlayRX_sim|Play RX Sim|playrx.sim|src/sim/sim_receiver.cpp,src/sim/sim_adapters.cpp|ARX_EDITION_RX,ANALOGRX_SIM")
  foreach(_app ${_mac_apps})
    string(REPLACE "|" ";" _f "${_app}")
    list(GET _f 0 t)
    list(GET _f 1 product)
    list(GET _f 2 idsuffix)
    list(GET _f 3 extra)
    list(GET _f 4 defs)
    string(REPLACE "," ";" extra "${extra}")
    string(REPLACE "," ";" defs "${defs}")
    add_executable(${t} MACOSX_BUNDLE ${MAC_COMMON} ${extra})
    target_compile_definitions(${t} PRIVATE ${defs})
    target_include_directories(${t} BEFORE PRIVATE ${MAC_INCLUDES})
    target_link_libraries(${t} PRIVATE kepyur_dsp ${ARX_HDZ_LIB} wsdrcore PkgConfig::TURBOJPEG
                          "-framework Cocoa" "-framework WebKit" "-framework AVFoundation" "-framework CoreMedia"
                          "-framework CoreVideo" "-framework VideoToolbox" "-framework Foundation")
    target_compile_options(${t} PRIVATE -O2 -Wall -Wno-format)
    set_target_properties(${t} PROPERTIES
      OUTPUT_NAME "${product}"
      MACOSX_BUNDLE_INFO_PLIST ${CMAKE_CURRENT_SOURCE_DIR}/mac/Info.plist.in
      MACOSX_BUNDLE_BUNDLE_NAME "${product}"
      MACOSX_BUNDLE_GUI_IDENTIFIER "io.github.playrx.${idsuffix}"
      MACOSX_BUNDLE_SHORT_VERSION_STRING "${ARX_VERSION_SHORT}"  # macOS wants x.y.z here; the build number is in the bundle version
      MACOSX_BUNDLE_BUNDLE_VERSION "${ARX_VERSION}")
    # the web UI inside the app: Contents/Resources/web
    add_custom_command(TARGET ${t} POST_BUILD
      COMMAND ${CMAKE_COMMAND} -E copy_directory ${CMAKE_CURRENT_SOURCE_DIR}/web "$<TARGET_BUNDLE_CONTENT_DIR:${t}>/Resources/web")
  endforeach()

# ---------------------------------------------------------------------------------------------------- Linux
else()
  # headless: no window; the UI in a browser at http://<this-computer>:8090/
  find_package(PkgConfig REQUIRED)
  find_package(Threads REQUIRED)
  pkg_check_modules(TURBOJPEG REQUIRED IMPORTED_TARGET libturbojpeg)
  # the app window on a Linux desktop: WebKitGTK through webview (as WebView2 / WKWebView on Windows / macOS). Without
  # it (Raspberry Pi OS Lite, a server) the app is headless only; with it, it is still headless without a display.
  option(ARX_LINUX_WINDOW "Linux: the app window (needs WebKitGTK: webkit2gtk-4.1 or webkitgtk-6.0)" ON)
  if(ARX_LINUX_WINDOW)
    pkg_check_modules(WEBKIT QUIET IMPORTED_TARGET gtk+-3.0 webkit2gtk-4.1)
    if(NOT WEBKIT_FOUND)
      pkg_check_modules(WEBKIT QUIET IMPORTED_TARGET gtk4 webkitgtk-6.0)
    endif()
    if(WEBKIT_FOUND)
      message(STATUS "Linux: the app window (WebKitGTK)")
    else()
      message(STATUS "Linux: WebKitGTK not found (webkit2gtk-4.1): headless only")
    endif()
  endif()
  set(LINUX_COMMON src/app/main.cpp src/radio/radio.cpp ${ARX_HDZ_SOURCE} src/radio/gain_control.cpp src/radio/analog_gain.cpp src/platform/perf.cpp src/radio/combine.cpp src/feeds/feed_server.cpp
                   src/timing/timing.cpp src/stream/live_out.cpp src/capture/capture_stub.cpp src/capture/net_feed.cpp
                   src/platform/keep_awake_linux.cpp)
  set_source_files_properties(src/app/main.cpp PROPERTIES COMPILE_DEFINITIONS ARX_VERSION="${ARX_VERSION}")
  add_executable(PlayRX ${LINUX_COMMON} src/radio/adapters.cpp)
  add_executable(PlayRX_sim ${LINUX_COMMON} ${SIM_SOURCES})
  target_compile_definitions(PlayRX_sim PRIVATE ANALOGRX_SIM)
  set_target_properties(PlayRX PROPERTIES OUTPUT_NAME play-rx)
  set_target_properties(PlayRX_sim PROPERTIES OUTPUT_NAME play-rx-sim)
  foreach(t PlayRX PlayRX_sim)
    target_compile_definitions(${t} PRIVATE ARX_EDITION_RX)
    target_include_directories(${t} BEFORE PRIVATE src/capture src/stream src/platform src/app src/radio src/feeds src/sim src/timing)
    target_link_libraries(${t} PRIVATE kepyur_dsp ${ARX_HDZ_LIB} wsdrcore PkgConfig::TURBOJPEG Threads::Threads)
    if(WEBKIT_FOUND)
      target_compile_definitions(${t} PRIVATE ARX_LINUX_WINDOW)
      target_include_directories(${t} PRIVATE third_party/webview)
      target_link_libraries(${t} PRIVATE PkgConfig::WEBKIT)
    endif()
    target_compile_options(${t} PRIVATE -O3 -Wall -Wno-format)  # -O3 like kepyur_dsp: the radio work is CPU-bound on a Pi
  endforeach()
endif()
