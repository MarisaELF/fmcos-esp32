idf_component_register(
    SRCS
        cli_main_port.cpp
    INCLUDE_DIRS
        .
    REQUIRES
        src
        console
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -fexceptions -Wno-unused-parameter -Wno-unused-variable)
target_compile_definitions(${COMPONENT_LIB} PRIVATE ESP_PLATFORM)
