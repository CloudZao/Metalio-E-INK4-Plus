# ebook-emulator 构建（原生 SDL / Emscripten WASM）

# 本仓：tools/ebook/emulator → ../../../main
set(ESP_MAIN "${CMAKE_CURRENT_SOURCE_DIR}/../../../main" CACHE PATH "ESP32 main 源码根")

if(NOT EXISTS "${ESP_MAIN}/business/reader/book_session.cc")
    message(FATAL_ERROR "ESP_MAIN 无效: ${ESP_MAIN}")
endif()

set(EBOOK_INCLUDES
    ${CMAKE_CURRENT_SOURCE_DIR}/src/esp_compat
    ${CMAKE_CURRENT_SOURCE_DIR}/src/font
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emulator
    ${ESP_MAIN}
    ${ESP_MAIN}/business/reader
    ${ESP_MAIN}/ui/common/drawing/font
    ${ESP_MAIN}/boards/common
    ${CMAKE_CURRENT_SOURCE_DIR}
)

set(EBOOK_READER_SRC
    ${ESP_MAIN}/business/reader/book_session.cc
    ${ESP_MAIN}/business/reader/book_session_nav.cc
    ${ESP_MAIN}/business/reader/book_session_structure_cache.cc
    ${ESP_MAIN}/business/reader/book_disk_cache.cc
    ${ESP_MAIN}/business/reader/book_bookmarks.cc
    ${ESP_MAIN}/business/reader/ebook_document.cc
    ${ESP_MAIN}/business/reader/epub_document.cc
    ${ESP_MAIN}/business/reader/html_content.cc
    ${ESP_MAIN}/infra/image/image_geometry.cc
    ${ESP_MAIN}/infra/image/image_tone.cc
    ${ESP_MAIN}/infra/storage/file_write.cc
    ${ESP_MAIN}/infra/storage/storage_error.cc
    ${ESP_MAIN}/infra/storage/sd_file_commit.cc
    ${ESP_MAIN}/business/reader/text_encoding.cc
    ${ESP_MAIN}/business/reader/txt_chapter.cc
    ${ESP_MAIN}/business/reader/zip_reader.cc
)

set(EBOOK_FONT_SRC
    ${ESP_MAIN}/ui/common/drawing/font/epdfont.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/src/font/font_loader_emulator.c
    ${CMAKE_CURRENT_SOURCE_DIR}/src/font/fontpack_lvgl_emulator.cc
    ${CMAKE_CURRENT_SOURCE_DIR}/src/font/epdfont_emulator.cc
)

set(EBOOK_EMULATOR_SRC
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/book_reader_emulator.cpp
    ${CMAKE_CURRENT_SOURCE_DIR}/src/emulator/image_decode_emulator.cc
)

function(ebook_emulator_target target_name main_src)
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(language_header "${CMAKE_CURRENT_BINARY_DIR}/generated/lang_literals.h")
    if(NOT TARGET ebook_language_literals)
        add_custom_command(OUTPUT "${language_header}"
            COMMAND "${Python3_EXECUTABLE}" "${ESP_MAIN}/../tools/assets/gen_lang.py"
                --source "${ESP_MAIN}/assets/lang_home.cc" --output "${language_header}"
            DEPENDS "${ESP_MAIN}/../tools/assets/gen_lang.py" "${ESP_MAIN}/assets/lang_home.cc"
            VERBATIM)
        add_custom_target(ebook_language_literals DEPENDS "${language_header}")
    endif()
    add_executable(${target_name}
        ${main_src}
        ${EBOOK_EMULATOR_SRC}
        ${EBOOK_FONT_SRC}
        ${EBOOK_READER_SRC}
    )
    target_include_directories(${target_name} PRIVATE ${EBOOK_INCLUDES})
    target_include_directories(${target_name} PRIVATE "${CMAKE_CURRENT_BINARY_DIR}/generated")
    add_dependencies(${target_name} ebook_language_literals)
    target_compile_definitions(${target_name} PRIVATE EBOOK_EMULATOR=1)
    target_link_libraries(${target_name} lvgl_linux lvgl m z pthread)
endfunction()

# 原生 SDL 模拟器（480×800）
ebook_emulator_target(ebook_sim src/main_ebook.c)
