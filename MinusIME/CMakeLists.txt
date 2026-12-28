cmake_minimum_required(VERSION 3.26)
project(MinusIME VERSION 0.1.0 LANGUAGES C CXX)

if(NOT WIN32 OR NOT MSVC)
    message(FATAL_ERROR "MinusIME requires Windows and the MSVC toolchain with the Windows SDK.")
endif()

set(CMAKE_CXX_STANDARD 23)
set(CMAKE_CXX_STANDARD_REQUIRED ON)
set(CMAKE_CXX_EXTENSIONS OFF)
set(CMAKE_EXPORT_COMPILE_COMMANDS ON)
set(CMAKE_MSVC_RUNTIME_LIBRARY "MultiThreaded$<$<CONFIG:Debug>:Debug>")

add_compile_options(/utf-8 $<$<COMPILE_LANGUAGE:CXX>:/W4> $<$<COMPILE_LANGUAGE:CXX>:/permissive->)
add_compile_definitions(UNICODE _UNICODE NOMINMAX WIN32_LEAN_AND_MEAN _WIN32_WINNT=0x0A00)

add_library(ime_engine STATIC src/engine.cpp src/wubi.cpp src/cell_dictionary.cpp)
target_include_directories(ime_engine PUBLIC src)
target_link_libraries(ime_engine PRIVATE winsqlite3)

enable_language(RC)
add_library(ime_service OBJECT src/service.cpp src/settings.cpp src/wubi_dialog.cpp src/settings.rc src/cell_dictionary_dialog.cpp
    src/skin.cpp)
target_include_directories(ime_service PRIVATE src)
set_property(SOURCE src/settings.rc PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pinyin.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/wubi.ico"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/pinyin-status.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/wubi-status.ico")
add_library(miniz STATIC third_party/miniz/miniz.c)
target_include_directories(miniz PUBLIC third_party/miniz)
target_compile_definitions(miniz PUBLIC MINIZ_NO_STDIO MINIZ_NO_ARCHIVE_WRITING_APIS MINIZ_NO_ZLIB_COMPATIBLE_NAMES)
target_link_libraries(ime_engine PRIVATE miniz)

add_library(ime_skin STATIC src/skin_convert.cpp src/skin_archive.cpp src/skin_fonts.cpp src/skin_import.cpp)
target_include_directories(ime_skin PUBLIC src)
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
add_executable(MinusOnline WIN32 src/online.cpp src/online_toolbar.cpp src/online.rc src/online.manifest src/download.cpp)
set_property(SOURCE src/online.rc PROPERTY OBJECT_DEPENDS
    "${CMAKE_CURRENT_SOURCE_DIR}/src/minusime.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/pinyin.ico"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/wubi.ico")
set_target_properties(MinusOnline PROPERTIES OUTPUT_NAME MinusOnline-${online_arch})
target_include_directories(MinusOnline SYSTEM PRIVATE "${webview2_SOURCE_DIR}/build/native/include")
target_link_libraries(MinusOnline PRIVATE ime_engine ime_skin winhttp shell32 ole32 shlwapi version
    comctl32 gdiplus dwmapi
    "${webview2_SOURCE_DIR}/build/native/${online_arch}/WebView2LoaderStatic.lib")
add_dependencies(ime_service MinusOnline)
target_link_libraries(ime_service PUBLIC ime_engine ime_skin ole32 oleaut32 uuid advapi32 user32 gdi32 shell32 gdiplus
    d2d1 dwrite comctl32 winmm comdlg32)
foreach(target IN ITEMS MinusIME PinyinMinus WubiMinus)
    add_library(${target} SHARED src/server.cpp src/MinusIME.def)
    target_link_libraries(${target} PRIVATE ime_service)
endforeach()
target_compile_definitions(PinyinMinus PRIVATE MINUSIME_SCHEME=Pinyin)
target_compile_definitions(WubiMinus PRIVATE MINUSIME_SCHEME=Wubi)
add_executable(dict_compile tools/dict_compile.cpp)
target_link_libraries(dict_compile PRIVATE ime_engine)
add_executable(dict_convert tools/dict_convert.cpp)
target_link_libraries(dict_convert PRIVATE ime_engine)

set(dictionary_dir "${CMAKE_CURRENT_BINARY_DIR}/dictionaries")
function(compile_dictionary name mode source)
    set(scheme ${mode})
    set(input "${CMAKE_CURRENT_SOURCE_DIR}/data/${source}")
    if(mode STREQUAL "recode-wubi")
        set(scheme wubi)
        set(input "${dictionary_dir}/${source}")
        set(code_table ${ARGN})
    elseif(mode STREQUAL "wubi-extension")
        set(scheme wubi)
        set(code_table ${ARGN})
    endif()
    set(output "${dictionary_dir}/${name}.v1.dict")
    add_custom_command(OUTPUT "${output}"
        COMMAND ${CMAKE_COMMAND} -E make_directory "${dictionary_dir}"
        COMMAND dict_compile "${input}" "${output}.tmp" "${mode}" ${ARGN}
        COMMAND ${CMAKE_COMMAND} -E rename "${output}.tmp" "${output}"
        DEPENDS dict_compile "${input}" ${code_table}
        VERBATIM)
    set(dictionaries ${dictionaries} "${output}" PARENT_SCOPE)
    set(${scheme}_dicts ${${scheme}_dicts} "${name}.v1.dict" PARENT_SCOPE)
endfunction()
compile_dictionary(pinyin pinyin pinyin_simp.dict.yaml)
compile_dictionary(qq_pinyin pinyin qq_pinyin.txt priority-tsv)
compile_dictionary(sogou_pinyin pinyin sogou_pinyin.txt priority-tsv)
compile_dictionary(baidu_pinyin pinyin baidu_pinyin.txt tsv)
compile_dictionary(wanxiang_pinyin pinyin wanxiang_pinyin.txt tsv)
compile_dictionary(rime_ice_pinyin pinyin rime_ice_pinyin.txt tsv)
compile_dictionary(wubi wubi wubi86.dict.yaml)
compile_dictionary(qq_wubi86 wubi qq_wubi86.txt tsv)
compile_dictionary(sogou_wubi86 wubi sogou_wubi86.txt priority-tsv)
compile_dictionary(baidu_wubi wubi baidu_wubi.txt tsv)
compile_dictionary(jidian_wubi86 wubi wubi86_jidian.dict.yaml)
set(wubi86_dicts ${wubi_dicts})
compile_dictionary(wanxiang_wubi86 wubi-extension wanxiang_pinyin.txt "${CMAKE_CURRENT_SOURCE_DIR}/data/wubi86.dict.yaml")
foreach(version IN ITEMS 98 xsj)
    set(mapping "${CMAKE_CURRENT_SOURCE_DIR}/data/wubi${version}-codes.txt")
    compile_dictionary(wanxiang_wubi${version} wubi-extension wanxiang_pinyin.txt "${mapping}")
    foreach(base IN LISTS wubi86_dicts)
        string(REGEX REPLACE "wubi(86)?\\.v1\\.dict$" "wubi${version}" name "${base}")
        compile_dictionary(${name} recode-wubi "${base}" "${mapping}")
    endforeach()
endforeach()

# Include the Rime Ice source alongside its compiled dictionary.
set(common_data association.txt association.bin association-NOTICE.txt wanxiang-NOTICE.txt wanxiang-LICENSE)
set(pinyin_data
    cnchar-LICENSE pinyin-aux.txt
    pinyin_simp.dict.yaml pinyin-AUTHORS pinyin-LICENSE
    rime_ice_pinyin.txt rime_ice-NOTICE.txt)
set(wubi_data wubi86.dict.yaml wubi-AUTHORS wubi-LICENSE wubi-GPL-3.0 jidian-LICENSE
    wubi98-codes.txt wubixsj-codes.txt wubi-codes-NOTICE.txt wubi98-LICENSE)
set(runtime_data ${common_data} ${pinyin_data} ${wubi_data})
list(TRANSFORM runtime_data PREPEND "${CMAKE_CURRENT_SOURCE_DIR}/data/")
add_custom_target(ime_data
    COMMAND ${CMAKE_COMMAND} -E make_directory "$<TARGET_FILE_DIR:MinusIME>/data"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different
        ${runtime_data} ${dictionaries} "$<TARGET_FILE_DIR:MinusIME>/data"
    DEPENDS ${dictionaries}
    VERBATIM)
add_dependencies(ime_service ime_data)
install(TARGETS MinusIME PinyinMinus WubiMinus MinusOnline dict_convert RUNTIME DESTINATION .)
install(FILES "${webview2_SOURCE_DIR}/LICENSE.txt" DESTINATION . RENAME WebView2-LICENSE)
install(FILES ${runtime_data} ${dictionaries} DESTINATION data)
install(FILES ../LICENSE DESTINATION .)
install(FILES third_party/miniz/LICENSE DESTINATION . RENAME miniz-LICENSE)

add_custom_target(portable)
function(portable_package scheme product title example)
    set(staged "${CMAKE_CURRENT_SOURCE_DIR}/out")
    set(files ${common_data} ${${scheme}_data} ${${scheme}_dicts})
    list(TRANSFORM files PREPEND "${staged}/x64/data/" OUTPUT_VARIABLE sources)
    list(TRANSFORM files PREPEND "${product}/bin/data/")
    configure_file(portable.txt.in "${product}/README.txt" @ONLY NEWLINE_STYLE CRLF)
    set(archive "${product}")
    if(scheme STREQUAL "combined")
        set(archive "${title}")
        configure_file(src/minusime.ico "${product}/minusime.ico" COPYONLY)
        list(APPEND files "${product}/minusime.ico")
    endif()
    # Keep the Chinese ZIP name out of Ninja's code-page-dependent batch files.
    file(CONFIGURE OUTPUT "${product}/archive.cmake" CONTENT [=[
        file(ARCHIVE_CREATE OUTPUT "@staged@/@archive@-@PROJECT_VERSION@-portable.zip" FORMAT zip PATHS
            @product@/install.bat @product@/uninstall.bat @product@/deploy.bat @product@/README.txt
            @product@/bin/@product@-x64.dll @product@/bin/@product@-x86.dll
            @product@/bin/MinusOnline-x64.exe @product@/bin/MinusOnline-x86.exe @product@/bin/WebView2-LICENSE
            @product@/bin/LICENSE @product@/bin/miniz-LICENSE @files@)
    ]=] @ONLY)
    add_custom_target(portable_${scheme}
        COMMAND ${CMAKE_COMMAND} -E make_directory ${product}/bin/data
        COMMAND ${CMAKE_COMMAND} -E copy "${CMAKE_CURRENT_SOURCE_DIR}/install.bat"
            "${CMAKE_CURRENT_SOURCE_DIR}/uninstall.bat" "${CMAKE_CURRENT_SOURCE_DIR}/deploy.bat" ${product}/
        COMMAND ${CMAKE_COMMAND} -E copy "${staged}/x64/${product}.dll" ${product}/bin/${product}-x64.dll
        COMMAND ${CMAKE_COMMAND} -E copy "${staged}/x86/${product}.dll" ${product}/bin/${product}-x86.dll
        COMMAND ${CMAKE_COMMAND} -E copy "${staged}/x64/MinusOnline-x64.exe" "${staged}/x86/MinusOnline-x86.exe"
            "${staged}/x64/LICENSE" "${staged}/x64/miniz-LICENSE" "${staged}/x64/WebView2-LICENSE" ${product}/bin/
        COMMAND ${CMAKE_COMMAND} -E copy ${sources} ${product}/bin/data/
        # Ninja may put long command lists in a batch file. Return to it for the ZIP step.
        COMMAND call "${product}\\deploy.bat" check
        COMMAND ${CMAKE_COMMAND} -P ${product}/archive.cmake
        COMMENT "Packaging ${product} portable ZIP"
        VERBATIM)
    add_dependencies(portable portable_${scheme})
endfunction()
portable_package(pinyin PinyinMinus 拼音减减 "用拼音减减输入 nihao")
portable_package(wubi WubiMinus 五笔减减 "用五笔减减输入 wqvb")
set(combined_data ${pinyin_data} ${wubi_data})
set(combined_dicts ${pinyin_dicts} ${wubi_dicts})
portable_package(combined MinusIME 减减输入法 "用拼音减减输入 nihao，或用五笔减减输入 wqvb")

find_program(ISCC iscc HINTS "$ENV{ProgramFiles\(x86\)}/Inno Setup 6" "$ENV{LOCALAPPDATA}/Programs/Inno Setup 6")
if(ISCC)
    add_custom_target(installers
        COMMAND "${ISCC}" /DAppVersion=${PROJECT_VERSION} /DScheme=pinyin setup.iss
        COMMAND "${ISCC}" /DAppVersion=${PROJECT_VERSION} /DScheme=wubi setup.iss
        COMMAND "${ISCC}" /DAppVersion=${PROJECT_VERSION} /DScheme=combined setup.iss
        WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}"
        VERBATIM)
endif()

include(CTest)
if(BUILD_TESTING)
    add_executable(engine_test tests/engine_test.cpp)
    target_link_libraries(engine_test PRIVATE ime_engine miniz)
    add_dependencies(engine_test ime_data dict_convert)
    add_test(NAME engine COMMAND engine_test "$<TARGET_FILE_DIR:MinusIME>/data")
    add_executable(tsf_test tests/tsf_test.cpp)
    target_include_directories(tsf_test PRIVATE src)
    target_link_libraries(tsf_test PRIVATE ole32 oleaut32 uuid user32 advapi32 shell32 comctl32)
    add_dependencies(tsf_test MinusIME PinyinMinus WubiMinus)
    add_test(NAME tsf COMMAND tsf_test "$<TARGET_FILE:MinusIME>")
    add_test(NAME tsf_pinyin COMMAND tsf_test "$<TARGET_FILE:PinyinMinus>" Pinyin--)
    add_test(NAME tsf_wubi COMMAND tsf_test "$<TARGET_FILE:WubiMinus>" Wubi--)
    set_tests_properties(tsf tsf_pinyin tsf_wubi PROPERTIES RESOURCE_LOCK tsf)
    if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../input-method-skins")
        add_executable(skin_test tests/skin_test.cpp src/skin.cpp src/settings.rc)
        target_compile_definitions(skin_test PRIVATE MINUSIME_SKIN_TEST)
        target_link_libraries(skin_test PRIVATE ime_skin ole32 windowscodecs user32 gdi32 gdiplus d2d1 dwrite comctl32)
        add_test(NAME skin COMMAND skin_test "${CMAKE_CURRENT_SOURCE_DIR}/../input-method-skins"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/status-logo.bps")
    endif()
endif()
