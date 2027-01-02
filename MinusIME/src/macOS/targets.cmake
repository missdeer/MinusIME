add_library(ime_bridge STATIC src/skin_archive.cpp src/skin_format.cpp src/macOS/Skin.cpp src/macOS/Bridge.cpp)
target_link_libraries(ime_bridge PUBLIC ime_engine PRIVATE miniz xml2)

execute_process(COMMAND xcrun --sdk macosx --show-sdk-path OUTPUT_VARIABLE mac_sdk OUTPUT_STRIP_TRAILING_WHITESPACE)
target_include_directories(ime_bridge SYSTEM PRIVATE "${mac_sdk}/usr/include/libxml2")

enable_language(Swift)
set(mac src/macOS)
set(frontend ${mac}/PanelRenderer.swift ${mac}/Controller.swift ${mac}/Panels.swift ${mac}/Status.swift ${mac}/Preferences.swift
    ${mac}/DucklingCandidates.swift ${mac}/SettingsLayout.swift ${mac}/Options.swift ${mac}/Resources.swift)
add_executable(MinusIME MACOSX_BUNDLE ${mac}/main.swift ${frontend})
set_target_properties(MinusIME PROPERTIES
    MACOSX_BUNDLE_INFO_PLIST "${CMAKE_CURRENT_SOURCE_DIR}/${mac}/Info.plist.in")
function(configure_frontend target)
    set_target_properties(${target} PROPERTIES Swift_LANGUAGE_VERSION 5)
    target_compile_options(${target} PRIVATE -import-objc-header "${CMAKE_CURRENT_SOURCE_DIR}/${mac}/Bridge.h")
    target_link_libraries(${target} PRIVATE ime_bridge "-framework AppKit" "-framework InputMethodKit"
        "-framework MetalKit" "-framework Metal" "-framework CoreImage" "-framework WebKit")
endfunction()
configure_frontend(MinusIME)
set(resources "$<TARGET_BUNDLE_CONTENT_DIR:MinusIME>/Resources")
add_dependencies(MinusIME ime_data dict_convert)
# Resource changes must trigger a fresh signature even when no Swift source changed.
set_property(TARGET MinusIME APPEND PROPERTY LINK_DEPENDS
    "$<TARGET_FILE:dict_convert>" "${CMAKE_CURRENT_SOURCE_DIR}/${mac}/Bridge.h"
    ${runtime_data} ${dictionaries} "${CMAKE_CURRENT_SOURCE_DIR}/${mac}/InfoPlist.strings"
    "${CMAKE_CURRENT_SOURCE_DIR}/${mac}/Info.plist.in" "${CMAKE_CURRENT_SOURCE_DIR}/../LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/third_party/miniz/LICENSE"
    "${CMAKE_CURRENT_SOURCE_DIR}/${mac}/Panels.metal"
    "${CMAKE_CURRENT_SOURCE_DIR}/tools/macOS/MenuIcons.swift"
    "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/pinyin-status.ico" "${CMAKE_CURRENT_SOURCE_DIR}/src/win32/wubi-status.ico")
add_custom_command(TARGET MinusIME POST_BUILD
    COMMAND ${CMAKE_COMMAND} -E make_directory "${resources}/zh-Hans.lproj" "${resources}/../Helpers"
    COMMAND ${CMAKE_COMMAND} -E copy "$<TARGET_FILE:dict_convert>" "${resources}/../Helpers/dict_convert"
    COMMAND /usr/bin/codesign --force --sign - "${resources}/../Helpers/dict_convert"
    COMMAND ${CMAKE_COMMAND} -E copy_directory_if_different "${data_dir}" "${resources}/data"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${mac}/Panels.metal "${resources}/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${mac}/InfoPlist.strings "${resources}/zh-Hans.lproj/"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ${mac}/InfoPlist.strings "${resources}/zh-Hans.lproj/Localizable.strings"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different ../LICENSE "${resources}/LICENSE"
    COMMAND ${CMAKE_COMMAND} -E copy_if_different third_party/miniz/LICENSE "${resources}/miniz-LICENSE"
    COMMAND /usr/bin/xcrun swift tools/macOS/MenuIcons.swift "${resources}"
    COMMAND /usr/bin/sips -s format png src/win32/pinyin-status.ico --out "${resources}/pinyin.png"
    COMMAND /usr/bin/sips -s format png src/win32/wubi-status.ico --out "${resources}/wubi.png"
    COMMAND ${CMAKE_COMMAND} -E rm -f "$<TARGET_FILE:MinusIME>.d"
    COMMAND /usr/bin/codesign --force --sign - "$<TARGET_BUNDLE_DIR:MinusIME>"
    WORKING_DIRECTORY "${CMAKE_CURRENT_SOURCE_DIR}" VERBATIM)
install(TARGETS MinusIME BUNDLE DESTINATION .)
configure_file(${mac}/package.cmake.in package-mac.cmake @ONLY)
add_custom_target(mac_packages
    COMMAND ${CMAKE_COMMAND} "-Dbundle=$<TARGET_BUNDLE_DIR:MinusIME>" -P package-mac.cmake
    DEPENDS MinusIME VERBATIM)
if(BUILD_TESTING)
    configure_file(${mac}/Panels.metal Panels.metal COPYONLY)
    add_executable(mac_input_test tests/macOS/main.swift tests/macOS/Duckling.swift tests/macOS/Integration.swift ${frontend})
    configure_frontend(mac_input_test)
    add_dependencies(mac_input_test MinusIME)
    add_test(NAME mac_input COMMAND mac_input_test "${resources}/data")
    file(GLOB_RECURSE skins CONFIGURE_DEPENDS "../input-method-skins/*.ssf" "../input-method-skins/*.qpys"
        "../input-method-skins/*.bps" "../input-method-skins/*.skn")
    add_test(NAME skin COMMAND mac_input_test "${resources}/data" "${CMAKE_CURRENT_SOURCE_DIR}/tests/status-logo.bps"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/split.qpys" "${CMAKE_CURRENT_SOURCE_DIR}/tests/animated.bps"
        "${CMAKE_CURRENT_SOURCE_DIR}/tests/animated.ssf" "${CMAKE_CURRENT_SOURCE_DIR}/tests/indexed.ssf" ${skins})
    if(duckling_skins)
        add_test(NAME skin_duckling COMMAND mac_input_test "${resources}/data" ${duckling_skins})
    endif()
    add_test(NAME mac_signature COMMAND /usr/bin/codesign --verify --strict --deep "$<TARGET_BUNDLE_DIR:MinusIME>")
endif()
