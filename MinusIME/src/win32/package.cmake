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
        configure_file(src/win32/minusime.ico "${product}/minusime.ico" COPYONLY)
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

if(BUILD_TESTING)
    add_executable(tsf_test tests/tsf_test.cpp)
    target_include_directories(tsf_test PRIVATE src src/win32)
    target_link_libraries(tsf_test PRIVATE ole32 oleaut32 uuid user32 advapi32 shell32 comctl32)
    add_dependencies(tsf_test MinusIME PinyinMinus WubiMinus)
    add_test(NAME tsf COMMAND tsf_test "$<TARGET_FILE:MinusIME>")
    add_test(NAME tsf_pinyin COMMAND tsf_test "$<TARGET_FILE:PinyinMinus>" Pinyin--)
    add_test(NAME tsf_wubi COMMAND tsf_test "$<TARGET_FILE:WubiMinus>" Wubi--)
    set_tests_properties(tsf tsf_pinyin tsf_wubi PROPERTIES RESOURCE_LOCK tsf)
    if(duckling_skins OR IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../input-method-skins")
        add_executable(skin_test tests/skin_test.cpp src/win32/skin.cpp src/win32/settings.rc)
        target_compile_definitions(skin_test PRIVATE MINUSIME_SKIN_TEST)
        target_link_libraries(skin_test PRIVATE ime_skin ole32 windowscodecs user32 gdi32 gdiplus d2d1 dwrite comctl32)
    endif()
    if(duckling_skins)
        add_test(NAME skin_duckling COMMAND skin_test --duckling "${CMAKE_CURRENT_SOURCE_DIR}/../Skins")
    endif()
    if(IS_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}/../input-method-skins")
        add_test(NAME skin COMMAND skin_test "${CMAKE_CURRENT_SOURCE_DIR}/../input-method-skins"
            "${CMAKE_CURRENT_SOURCE_DIR}/tests/status-logo.bps")
    endif()
endif()
