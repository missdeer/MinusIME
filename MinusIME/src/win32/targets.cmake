enable_language(RC)
add_library(ime_service OBJECT src/win32/service.cpp src/win32/settings.cpp src/win32/wubi_dialog.cpp src/win32/settings.rc src/win32/cell_dictionary_dialog.cpp
    src/win32/skin.cpp)
target_include_directories(ime_service PRIVATE src src/win32)
set_property(SOURCE src/win32/settings.rc PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/pinyin.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/wubi.ico"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/pinyin-status.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/wubi-status.ico")
add_library(ime_skin STATIC src/skin_archive.cpp src/skin_format.cpp src/win32/skin_convert.cpp src/win32/skin_archive.cpp src/win32/skin_fonts.cpp src/win32/skin_import.cpp)
target_include_directories(ime_skin PUBLIC src src/win32)
target_link_libraries(ime_skin PRIVATE miniz ole32 uuid bcrypt shlwapi xmllite windowscodecs user32 dwrite shell32)

include(FetchContent)
FetchContent_Declare(webview2
    URL https://api.nuget.org/v3-flatcontainer/microsoft.web.webview2/1.0.3537.50/microsoft.web.webview2.1.0.3537.50.nupkg
    URL_HASH SHA256=5ea526bbd728adda0da4d31219267e96460494a427e4894c4e09d9f320f4b9aa)
FetchContent_MakeAvailable(webview2)
if(CMAKE_SIZEOF_VOID_P EQUAL 8)
    set(online_arch x64)
else()
    set(online_arch x86)
endif()
add_executable(MinusOnline WIN32 src/win32/online.cpp src/win32/online_toolbar.cpp src/win32/online.rc src/win32/online.manifest src/win32/download.cpp)
set_property(SOURCE src/win32/online.rc PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/minusime.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/pinyin.ico"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/wubi.ico")
set_target_properties(MinusOnline PROPERTIES OUTPUT_NAME MinusOnline-${online_arch})
target_include_directories(MinusOnline SYSTEM PRIVATE "${webview2_SOURCE_DIR}/build/native/include")
target_link_libraries(MinusOnline PRIVATE ime_engine ime_skin winhttp shell32 ole32 shlwapi version
    comctl32 gdiplus dwmapi
    "${webview2_SOURCE_DIR}/build/native/${online_arch}/WebView2LoaderStatic.lib")
add_dependencies(ime_service MinusOnline)
target_link_libraries(ime_service PUBLIC ime_engine ime_skin ole32 oleaut32 uuid advapi32 user32 gdi32 shell32 gdiplus
    d2d1 dwrite comctl32 winmm comdlg32)
foreach(target IN ITEMS MinusIME PinyinMinus WubiMinus)
    add_library(${target} SHARED src/win32/server.cpp src/win32/MinusIME.def)
    target_link_libraries(${target} PRIVATE ime_service)
endforeach()
target_compile_definitions(PinyinMinus PRIVATE MINUSIME_SCHEME=Pinyin)
target_compile_definitions(WubiMinus PRIVATE MINUSIME_SCHEME=Wubi)
