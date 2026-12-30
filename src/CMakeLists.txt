idf_component_register(
    SRCS
        commands.cpp
        crypto.cpp
        highlevel.cpp
        pn532.cpp
        scan.cpp
        transport.cpp
        types.cpp
    INCLUDE_DIRS
        "${CMAKE_CURRENT_LIST_DIR}/../include"
    REQUIRES
        esp_driver_uart
)

target_compile_features(${COMPONENT_LIB} PUBLIC cxx_std_17)
target_compile_options(${COMPONENT_LIB} PRIVATE -Wall -Wextra -fexceptions)
