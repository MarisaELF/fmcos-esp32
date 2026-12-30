#include "sdkconfig.h"
#include "driver/uart.h"
#include "driver/uart_vfs.h"
#include <cstdio>

int cli_main();

// Initialize console UART
static void init_console_uart() {
    const uart_port_t port = static_cast<uart_port_t>(CONFIG_ESP_CONSOLE_UART_NUM);
    fflush(stdout);
    uart_vfs_dev_port_set_rx_line_endings(port, ESP_LINE_ENDINGS_CR);
    uart_vfs_dev_port_set_tx_line_endings(port, ESP_LINE_ENDINGS_CRLF);
    if (!uart_is_driver_installed(port)) {
        uart_config_t cfg = {};
        cfg.baud_rate = CONFIG_ESP_CONSOLE_UART_BAUDRATE;
        cfg.data_bits = UART_DATA_8_BITS;
        cfg.parity = UART_PARITY_DISABLE;
        cfg.stop_bits = UART_STOP_BITS_1;
        cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
        cfg.source_clk = UART_SCLK_DEFAULT;
        if (uart_driver_install(port, 512, 0, 0, nullptr, 0) == ESP_OK) {
            uart_param_config(port, &cfg);
        }
    }
    uart_vfs_dev_use_driver(port);
    setvbuf(stdin, nullptr, _IONBF, 0);
}

extern "C" int app_main(void) {
    init_console_uart();
    return cli_main();
}
