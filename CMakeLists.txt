cmake_minimum_required(VERSION 3.16)
project(SimpleFlash C)

# 通用 SPI NOR Flash 驱动核心（平台无关，不依赖任何 MCU SDK）
add_library(simpleflash STATIC
    src/nor_flash.c
    src/parts/w25q.c
)
target_include_directories(simpleflash
    PUBLIC  ${CMAKE_CURRENT_SOURCE_DIR}/include
    PRIVATE ${CMAKE_CURRENT_SOURCE_DIR}/src
)

option(SIMPLEFLASH_BUILD_TESTS "Build host-side mock tests" OFF)
if(SIMPLEFLASH_BUILD_TESTS)
    enable_testing()
    add_executable(simpleflash_test
        test/mock_bus.c
        test/test_basic.c
    )
    target_include_directories(simpleflash_test PRIVATE test)
    target_link_libraries(simpleflash_test PRIVATE simpleflash)
    add_test(NAME simpleflash_test COMMAND simpleflash_test)
endif()
