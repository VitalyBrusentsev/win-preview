cmake_minimum_required(VERSION 3.24)
project(WinPreview VERSION 0.1.0 LANGUAGES CXX RC)

include(FetchContent)

set(webview2_url "https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.4370.26/microsoft.web.webview2.1.0.4370.26.nupkg")
set(markdown_it_url "https://registry.npmjs.org/markdown-it/-/markdown-it-15.0.3.tgz")
set(highlightjs_url "https://registry.npmjs.org/@highlightjs/cdn-assets/-/cdn-assets-11.12.0.tgz")
if(EXISTS "${CMAKE_SOURCE_DIR}/build/downloads/webview2.zip")
    set(webview2_url "${CMAKE_SOURCE_DIR}/build/downloads/webview2.zip")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/build/downloads/markdown-it.tgz")
    set(markdown_it_url "${CMAKE_SOURCE_DIR}/build/downloads/markdown-it.tgz")
endif()
if(EXISTS "${CMAKE_SOURCE_DIR}/build/downloads/highlightjs.tgz")
    set(highlightjs_url "${CMAKE_SOURCE_DIR}/build/downloads/highlightjs.tgz")
endif()

FetchContent_Declare(webview2 URL "${webview2_url}"
    DOWNLOAD_NAME webview2.zip
    URL_HASH SHA256=1c0dacac84b70109b3fd42f90c53a0ba942abc3a87590d7a4e0ccd86e4a06cf4
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE)
FetchContent_Declare(markdown_it URL "${markdown_it_url}"
    DOWNLOAD_NAME markdown-it.tgz
    URL_HASH SHA256=98a7453983ab0e268c17dbd5260bf7190ba46b4cca912327fc1c1a2578e4b56d
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR unused)
FetchContent_Declare(highlightjs URL "${highlightjs_url}"
    DOWNLOAD_NAME highlightjs.tgz
    URL_HASH SHA256=b8a006d30f45afe783072569f3d69c5b60c0e7b9ca28cd474e12f2584e2a3bd9
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE
    SOURCE_SUBDIR unused)
set(dxf_url "https://registry.npmjs.org/dxf-parser/-/dxf-parser-1.1.2.tgz")
if(EXISTS "${CMAKE_SOURCE_DIR}/build/downloads/dxf.tgz")
    set(dxf_url "${CMAKE_SOURCE_DIR}/build/downloads/dxf.tgz")
endif()
FetchContent_Declare(dxf URL "${dxf_url}" DOWNLOAD_NAME dxf.tgz
    URL_HASH SHA256=7d0dd662abab9a3e9a0335a5ff9c112f637c6c994be4961d04fc44ddbcb7c489
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR unused)
set(pdfjs_url "https://registry.npmjs.org/pdfjs-dist/-/pdfjs-dist-6.5.438.tgz")
if(EXISTS "${CMAKE_SOURCE_DIR}/build/downloads/pdfjs.tgz")
    set(pdfjs_url "${CMAKE_SOURCE_DIR}/build/downloads/pdfjs.tgz")
endif()
FetchContent_Declare(pdfjs URL "${pdfjs_url}"
    URL_HASH SHA256=7461aefcd27c4ef0dd76f9ca5760f09466eb6b3f934432670c12132e7b3d6faa
    DOWNLOAD_EXTRACT_TIMESTAMP TRUE SOURCE_SUBDIR unused)
FetchContent_MakeAvailable(webview2 markdown_it highlightjs dxf pdfjs)
set(pdf_bundle "${pdfjs_SOURCE_DIR}/build/pdf.min.mjs")
set(pdf_worker "${pdfjs_SOURCE_DIR}/build/pdf.worker.min.mjs")
set(pdf_license "${pdfjs_SOURCE_DIR}/LICENSE")
set(table_shell "${CMAKE_CURRENT_SOURCE_DIR}/src/table_preview.html")
set(pdf_shell "${CMAKE_CURRENT_SOURCE_DIR}/src/pdf_preview.html")
set(dxf_bundle "${dxf_SOURCE_DIR}/dist/dxf-parser.js")
set(dxf_license "${dxf_SOURCE_DIR}/LICENSE")
set(image_shell "${CMAKE_CURRENT_SOURCE_DIR}/src/image_preview.html")

set(highlight_scripts "${highlightjs_SOURCE_DIR}/highlight.min.js")
foreach(grammar IN ITEMS cmake dockerfile dos fsharp glsl haskell nix powershell protobuf)
    list(APPEND highlight_scripts "${highlightjs_SOURCE_DIR}/languages/${grammar}.min.js")
endforeach()
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS "${highlight_scripts}")
set(highlight_content "")
foreach(script IN LISTS highlight_scripts)
    file(READ "${script}" script_content)
    string(APPEND highlight_content "${script_content}\n")
endforeach()
set(highlight_bundle "${CMAKE_CURRENT_BINARY_DIR}/highlight-browser.js")
file(CONFIGURE OUTPUT "${highlight_bundle}" CONTENT "@highlight_content@" @ONLY)

set(highlight_light "${highlightjs_SOURCE_DIR}/styles/github.min.css")
set(highlight_dark "${highlightjs_SOURCE_DIR}/styles/github-dark.min.css")
set(highlight_license "${highlightjs_SOURCE_DIR}/LICENSE")
set(highlight_helper "${CMAKE_CURRENT_SOURCE_DIR}/src/code_highlighting.js")
set(source_shell "${CMAKE_CURRENT_SOURCE_DIR}/src/source_preview.html")
set(markdown_bundle "${markdown_it_SOURCE_DIR}/dist/browser/markdown-it.umd.min.js")
set(markdown_shell "${CMAKE_CURRENT_SOURCE_DIR}/src/markdown_preview.html")
set(markdown_license "${markdown_it_SOURCE_DIR}/LICENSE")
set(resource_hashes "")
foreach(asset IN ITEMS table_shell pdf_bundle pdf_worker pdf_license pdf_shell
                       image_shell dxf_bundle dxf_license markdown_bundle markdown_shell markdown_license source_shell
                       highlight_bundle highlight_light highlight_dark highlight_license highlight_helper)
    file(SHA256 "${${asset}}" asset_hash)
    string(APPEND resource_hashes " ${asset_hash}")
    configure_file("${${asset}}" "${CMAKE_CURRENT_BINARY_DIR}/${asset}.bin" COPYONLY)
endforeach()
configure_file(src/preview_resources.rc.in preview_resources.rc @ONLY)

add_executable(WinPreview WIN32
    "${CMAKE_CURRENT_BINARY_DIR}/preview_resources.rc"
    src/main.cpp
    src/line_gutter.cpp
    src/explorer.cpp
    src/formats.cpp
    src/web_preview.cpp)
target_compile_features(WinPreview PRIVATE cxx_std_20)
target_compile_definitions(WinPreview PRIVATE UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN)
target_compile_options(WinPreview PRIVATE $<$<COMPILE_LANGUAGE:CXX>:/W4;/permissive-;/utf-8>)
target_include_directories(WinPreview SYSTEM PRIVATE "${webview2_SOURCE_DIR}/build/native/include")
target_link_libraries(WinPreview PRIVATE
    "${webview2_SOURCE_DIR}/build/native/x64/WebView2LoaderStatic.lib"
    user32 gdi32 ole32 oleaut32 shell32 shlwapi crypt32 uuid version)
