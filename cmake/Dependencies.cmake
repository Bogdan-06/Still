FetchContent_Declare(webview2
  URL https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4370.26/microsoft.web.webview2.1.0.4370.26.nupkg
  URL_HASH SHA256=1C0DACAC84B70109B3FD42F90C53A0BA942ABC3A87590D7A4E0CCD86E4A06CF4
  DOWNLOAD_NAME webview2.zip DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_MakeAvailable(webview2)
if(NOT STILL_BASELINE_ONLY)
  FetchContent_Declare(sqlite
    URL https://sqlite.org/2026/sqlite-amalgamation-3540100.zip
    URL_HASH SHA256=0A9C8E34352DAD46006AA82836D5383BFF9DC6BC9CE5A60553C05AA30E6AD1F9
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
  FetchContent_MakeAvailable(sqlite)
  FetchContent_Declare(miniz
    URL https://codeload.github.com/richgel999/miniz/tar.gz/refs/tags/3.1.1
    URL_HASH SHA256=8BB29C7BD6F22356E5583E794BED4A0B3E6DFCBCADB49974FC9270CCCA1E5557
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR unused)
  FetchContent_Declare(json
    URL https://codeload.github.com/nlohmann/json/tar.gz/refs/tags/v3.12.0
    URL_HASH SHA256=4B92EB0C06D10683F7447CE9406CB97CD4B453BE18D7279320F7B2F025C10187
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR unused)
  FetchContent_MakeAvailable(miniz json)
endif()
string(TOLOWER "${CMAKE_SYSTEM_PROCESSOR};${CMAKE_GENERATOR_PLATFORM}" still_arch)
if(still_arch MATCHES "arm64|aarch64")
  set(WEBVIEW2_ARCH arm64)
else()
  set(WEBVIEW2_ARCH x64)
endif()
set(WEBVIEW2_NATIVE "${webview2_SOURCE_DIR}/build/native/${WEBVIEW2_ARCH}")
set(WEBVIEW2_LOADER "${WEBVIEW2_NATIVE}/WebView2Loader.dll")
if(NOT MSVC)
  file(READ "${webview2_SOURCE_DIR}/build/native/include/WebView2.h" wv_header)
  string(REGEX MATCHALL "MIDL_INTERFACE\\(\"[0-9a-fA-F-]+\"\\)[ \t\r\n]+[A-Za-z0-9_]+" guids "${wv_header}")
  set(guid_declarations "#pragma once\n")
  foreach(declaration IN LISTS guids)
    string(REGEX REPLACE "MIDL_INTERFACE\\(\"([0-9a-fA-F-]+)\"\\)[ \t\r\n]+([A-Za-z0-9_]+)" "\\2;\\1" fields "${declaration}")
    list(GET fields 0 name)
    list(GET fields 1 guid)
    string(REPLACE "-" "" hex "${guid}")
    set(offset 0)
    set(args "")
    foreach(length 8 4 4 2 2 2 2 2 2 2 2)
      string(SUBSTRING "${hex}" ${offset} ${length} part)
      string(APPEND args ", 0x${part}")
      math(EXPR offset "${offset} + ${length}")
    endforeach()
    string(APPEND guid_declarations "__CRT_UUID_DECL(${name}${args})\n")
  endforeach()
  file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/webview_uuids.hpp" "${guid_declarations}")
endif()
