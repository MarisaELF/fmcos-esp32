#include "fmcos/pn532.hpp"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <memory>
#include <stdexcept>
#include <string>

#include "driver/uart.h"
#include "esp_err.h"

namespace fmcos {

namespace {

uint8_t checksum(const Bytes& data, size_t begin, size_t end) {
    uint8_t sum = 0;
    for (size_t i = begin; i < end; ++i) sum = static_cast<uint8_t>(sum + data[i]);
    return static_cast<uint8_t>(~sum + 1);
}

std::string uart_error(const char* what, esp_err_t err) {
    return std::string(what) + ": " + esp_err_to_name(err);
}

}  // namespace

struct Pn532::Impl {
    std::string device;
    uart_port_t port = UART_NUM_1;
    int tx_pin = 17;
    int rx_pin = 18;
    int baud = 115200;
    uint8_t max_targets = 1;
    uint16_t poll_timeout = 500;
    int io_timeout_ms = 2000;
    bool opened = false;
    bool target_active = false;

    ~Impl() { close_port(); }

    void close_port() {
        if (opened) {
            uart_driver_delete(port);
            opened = false;
        }
        target_active = false;
    }

    void write_all(const Bytes& data) {
        size_t off = 0;
        while (off < data.size()) {
            int n = uart_write_bytes(port, data.data() + off, data.size() - off);
            if (n < 0) {
                throw std::runtime_error(uart_error("PN532 UART write failed",
                                                    static_cast<esp_err_t>(n)));
            }
            if (n == 0) {
                throw std::runtime_error("PN532 UART write made no progress");
            }
            off += static_cast<size_t>(n);
        }
        esp_err_t err = uart_wait_tx_done(port, pdMS_TO_TICKS(io_timeout_ms));
        if (err != ESP_OK) {
            throw std::runtime_error(uart_error("PN532 UART flush failed", err));
        }
    }

    bool read_byte(uint8_t& out, std::chrono::steady_clock::time_point deadline) {
        for (;;) {
            auto now = std::chrono::steady_clock::now();
            if (now >= deadline) return false;
            int remaining_ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(deadline - now).count());
            if (remaining_ms <= 0) remaining_ms = 1;
            int n = uart_read_bytes(port, &out, 1, pdMS_TO_TICKS(remaining_ms));
            if (n == 1) return true;
            if (n < 0) {
                throw std::runtime_error(uart_error("PN532 UART read failed",
                                                    static_cast<esp_err_t>(n)));
            }
        }
    }

    struct Frame {
        Bytes data;  // TFI + payload (without checksum)
        Bytes raw;
    };

    bool try_parse_frame(const Bytes& buf, Frame& out, size_t& consumed) {
        // Locate preamble 00 00 FF. Keep a trailing partial preamble so that
        // byte-by-byte reads are not discarded.
        size_t start = 0;
        for (;;) {
            if (buf.size() < start + 3) {
                consumed = start;
                return false;
            }
            if (buf[start] == 0x00 && buf[start + 1] == 0x00 && buf[start + 2] == 0xFF) {
                break;
            }
            ++start;
        }
        if (buf.size() < start + 5) {
            consumed = start;
            return false;
        }
        uint8_t len = buf[start + 3];
        uint8_t lcs = buf[start + 4];
        // Special ACK frame: 00 00 FF 00 FF 00. It uses LEN=0, LCS=FF and is
        // not covered by the normal LEN + LCS == 0 rule.
        if (len == 0) {
            if (lcs != 0xFF) {
                consumed = start + 1;
                return false;
            }
            if (buf.size() < start + 6) {
                consumed = start;
                return false;
            }
            if (buf[start + 5] != 0x00) {
                consumed = start + 1;
                return false;
            }
            out.data.clear();
            out.raw.assign(buf.begin() + static_cast<std::ptrdiff_t>(start),
                           buf.begin() + static_cast<std::ptrdiff_t>(start + 6));
            consumed = start + 6;
            return true;
        }
        if (static_cast<uint8_t>(len + lcs) != 0x00) {
            consumed = start + 1;
            return false;
        }
        // 3 preamble + LEN + LCS + payload(len) + DCS + postamble
        size_t total = start + 7 + len;
        if (buf.size() < total) {
            consumed = start;
            return false;
        }
        // Validate DCS: sum(TFI + DATA) + DCS == 0
        uint8_t sum = 0;
        for (size_t i = 0; i < static_cast<size_t>(len); ++i) {
            sum = static_cast<uint8_t>(sum + buf[start + 5 + i]);
        }
        uint8_t dcs = buf[start + 5 + len];
        if (static_cast<uint8_t>(sum + dcs) != 0 || buf[start + total - 1] != 0x00) {
            consumed = start + 1;
            return false;
        }
        out.data.assign(buf.begin() + static_cast<std::ptrdiff_t>(start + 5),
                        buf.begin() + static_cast<std::ptrdiff_t>(start + 5 + len));
        out.raw.assign(buf.begin() + static_cast<std::ptrdiff_t>(start),
                       buf.begin() + static_cast<std::ptrdiff_t>(total));
        consumed = total;
        return true;
    }

    Frame read_frame(int timeout_ms) {
        auto deadline = std::chrono::steady_clock::now() + std::chrono::milliseconds(timeout_ms);
        Bytes buf;
        size_t consumed = 0;
        while (std::chrono::steady_clock::now() < deadline) {
            uint8_t b = 0;
            if (!read_byte(b, deadline)) break;
            buf.push_back(b);
            Frame f;
            size_t used = 0;
            if (try_parse_frame(buf, f, used)) {
                if (used < buf.size()) buf.erase(buf.begin(), buf.begin() + used);
                (void)consumed;
                return f;
            }
            if (used > 0 && used <= buf.size()) buf.erase(buf.begin(), buf.begin() + used);
        }
        throw std::runtime_error("PN532 response timeout");
    }

    Frame send_frame(const Bytes& payload, bool expect_ack = true) {
        Bytes frame;
        frame.reserve(payload.size() + 8);
        frame.push_back(0x00);
        frame.push_back(0x00);
        frame.push_back(0xFF);
        uint8_t len = static_cast<uint8_t>(payload.size());
        frame.push_back(len);
        frame.push_back(static_cast<uint8_t>(~len + 1));
        frame.insert(frame.end(), payload.begin(), payload.end());
        frame.push_back(checksum(frame, 5, 5 + payload.size()));
        frame.push_back(0x00);
        // PN532 HSU wake-up sequence, required before each frame on modules
        // that return to power-down between commands.
        static const uint8_t kWakeup[] = {0x55, 0x55, 0x00, 0x00, 0x00, 0x00, 0x00};
        Bytes tx;
        tx.reserve(sizeof(kWakeup) + frame.size());
        tx.insert(tx.end(), kWakeup, kWakeup + sizeof(kWakeup));
        tx.insert(tx.end(), frame.begin(), frame.end());
        write_all(tx);
        if (!expect_ack) return Frame{};
        Frame ack = read_frame(io_timeout_ms);
        if (!ack.raw.empty() && ack.raw.size() == 6 && ack.data.empty()) {
            // ACK received.
        } else if (!ack.data.empty() && ack.data.size() >= 2) {
            // Some adapters skip ACK; treat as response.
            return ack;
        }
        Frame resp = read_frame(io_timeout_ms);
        return resp;
    }

    Bytes command(const Bytes& cmd_body) {
        if (!opened) throw std::runtime_error("PN532 UART port is not open");
        Bytes payload;
        payload.reserve(cmd_body.size() + 1);
        payload.push_back(0xD4);
        payload.insert(payload.end(), cmd_body.begin(), cmd_body.end());
        Frame resp = send_frame(payload);
        if (resp.data.size() < 2 || resp.data[0] != 0xD5) {
            throw std::runtime_error("PN532 invalid response frame (missing 0xD5 TFI)");
        }
        // PN532 response command byte is request command + 1.
        uint8_t expected = static_cast<uint8_t>(cmd_body[0] + 1);
        if (resp.data[1] != expected) {
            char msg[64];
            std::snprintf(msg, sizeof(msg), "PN532 unexpected response command 0x%02X (wanted 0x%02X)",
                          resp.data[1], expected);
            throw std::runtime_error(msg);
        }
        return Bytes(resp.data.begin() + 2, resp.data.end());
    }
};

Pn532::Pn532() : impl_(std::make_unique<Impl>()) {}
Pn532::~Pn532() = default;

void Pn532::open(const std::string& device, int baud) {
    Options opt;
    opt.device = device;
    opt.baud = baud;
    open(opt);
}

void Pn532::open(const Options& options) {
    impl_->close_port();

    if (options.uart_port < 0 || options.uart_port >= UART_NUM_MAX) {
        throw std::runtime_error("PN532 invalid UART port: " +
                                 std::to_string(options.uart_port));
    }

    impl_->port = static_cast<uart_port_t>(options.uart_port);
    impl_->tx_pin = options.tx_pin;
    impl_->rx_pin = options.rx_pin;
    impl_->baud = options.baud;
    impl_->max_targets = options.max_targets;
    impl_->poll_timeout = options.poll_timeout;
    impl_->io_timeout_ms = options.io_timeout_ms;
    impl_->target_active = false;

    uart_config_t cfg = {};
    cfg.baud_rate = options.baud;
    cfg.data_bits = UART_DATA_8_BITS;
    cfg.parity = UART_PARITY_DISABLE;
    cfg.stop_bits = UART_STOP_BITS_1;
    cfg.flow_ctrl = UART_HW_FLOWCTRL_DISABLE;
    cfg.rx_flow_ctrl_thresh = 0;
    cfg.source_clk = UART_SCLK_DEFAULT;

    esp_err_t err = uart_param_config(impl_->port, &cfg);
    if (err != ESP_OK) {
        throw std::runtime_error(uart_error("PN532 uart_param_config failed", err));
    }
    err = uart_set_pin(impl_->port, options.tx_pin, options.rx_pin,
                       UART_PIN_NO_CHANGE, UART_PIN_NO_CHANGE);
    if (err != ESP_OK) {
        throw std::runtime_error(uart_error("PN532 uart_set_pin failed", err));
    }
    err = uart_driver_install(impl_->port, 4096, 0, 0, nullptr, 0);
    if (err != ESP_OK) {
        throw std::runtime_error(uart_error("PN532 uart_driver_install failed", err));
    }
    uart_flush_input(impl_->port);

    impl_->opened = true;
    impl_->device = options.device;
}

void Pn532::close() { impl_->close_port(); }
bool Pn532::is_open() const { return impl_->opened; }

void Pn532::set_io_timeout_ms(int timeout_ms) { impl_->io_timeout_ms = timeout_ms; }
void Pn532::set_max_targets(uint8_t max_targets) { impl_->max_targets = max_targets; }
void Pn532::set_poll_timeout(uint16_t timeout) { impl_->poll_timeout = timeout; }

Bytes Pn532::command(const Bytes& command_data) { return impl_->command(command_data); }

void Pn532::sam_configuration() {
    // SAMConfiguration: mode=normal(0x01), timeout=0x14 (1s), IRQ=0x01
    impl_->command(Bytes{0x14, 0x01, 0x14, 0x01});
}

std::vector<Bytes> Pn532::list_passive_targets() {
    Bytes cmd;
    cmd.push_back(0x4A);
    cmd.push_back(impl_->max_targets);
    cmd.push_back(0x00);  // 106 kbps type A
    Bytes resp;
    try {
        resp = impl_->command(cmd);
    } catch (const std::runtime_error& e) {
        // The PN532 does not send a response to InListPassiveTarget when no
        // card is in the field; it stays polling until a card appears or the
        // command is aborted by the next command.
        if (std::string(e.what()) == "PN532 response timeout") {
            impl_->target_active = false;
            // 清空 UART 缓冲区，避免残留数据影响后续命令
            uart_flush_input(impl_->port);
            // 发送 SAMConfiguration 来重置 PN532 状态，清除可能的残留响应
            try {
                impl_->command(Bytes{0x14, 0x01, 0x14, 0x01});
            } catch (...) {
                // 忽略错误，可能是因为 PN532 还在处理之前的命令
                uart_flush_input(impl_->port);
            }
            return {};
        }
        throw;
    }
    std::vector<Bytes> uids;
    if (resp.empty()) return uids;
    uint8_t count = resp[0];
    size_t pos = 1;
    for (uint8_t i = 0; i < count && pos < resp.size(); ++i) {
        if (pos + 2 > resp.size()) break;
        // Tg (1 byte), SENS_RES (2 bytes), SEL_RES (1 byte), NFCIDLength (1 byte), NFCID...
        uint8_t tg = resp[pos];
        (void)tg;
        pos += 1;
        if (pos + 2 > resp.size()) break;
        pos += 2;  // SENS_RES
        if (pos + 1 > resp.size()) break;
        pos += 1;  // SEL_RES
        if (pos + 1 > resp.size()) break;
        uint8_t id_len = resp[pos++];
        if (pos + id_len > resp.size()) break;
        Bytes uid(resp.begin() + static_cast<std::ptrdiff_t>(pos),
                  resp.begin() + static_cast<std::ptrdiff_t>(pos + id_len));
        uids.push_back(uid);
        pos += id_len;
        // ATS length if present
        if (pos < resp.size()) {
            uint8_t ats_len = resp[pos];
            if (pos + 1 + ats_len <= resp.size()) pos += 1 + ats_len;
            else pos = resp.size();
        }
    }
    impl_->target_active = !uids.empty();
    return uids;
}

Bytes Pn532::data_exchange(const Bytes& apdu) {
    if (!impl_->opened) throw std::runtime_error("PN532 UART port is not open");
    // InDataExchange: 0x40, Tg=0x01, data...
    Bytes cmd;
    cmd.reserve(apdu.size() + 2);
    cmd.push_back(0x40);
    cmd.push_back(0x01);
    cmd.insert(cmd.end(), apdu.begin(), apdu.end());
    Bytes resp = impl_->command(cmd);
    if (resp.empty()) throw std::runtime_error("PN532 InDataExchange empty response");
    uint8_t status = resp[0];
    if (status != 0x00) {
        char msg[64];
        std::snprintf(msg, sizeof(msg), "PN532 InDataExchange failed (status 0x%02X)", status);
        throw std::runtime_error(msg);
    }
    return Bytes(resp.begin() + 1, resp.end());
}

void Pn532::release() {
    if (!impl_->opened) return;
    try {
        // InRelease: 0x52, Tg=0x01
        impl_->command(Bytes{0x52, 0x01});
    } catch (...) {
    }
    impl_->target_active = false;
}

ApduTransport Pn532::transport() {
    return [this](const Bytes& apdu) -> Bytes {
        if (!impl_->target_active) {
            // 尝试选卡，如果没有卡片，会抛异常被外层捕获
            if (list_passive_targets().empty()) {
                throw std::runtime_error("PN532: no ISO14443A card present");
            }
        }
        try {
            return data_exchange(apdu);
        } catch (const std::exception&) {
            // The card may have left the field in the middle of an exchange.
            // Re-select once and retry the same APDU on the new activation.
            impl_->target_active = false;
            if (list_passive_targets().empty()) {
                throw std::runtime_error("PN532: no ISO14443A card present");
            }
            return data_exchange(apdu);
        }
    };
}

ApduTransport make_pn532_transport(const Pn532::Options& options) {
    auto pn = std::make_shared<Pn532>();
    pn->open(options);
    pn->sam_configuration();
    // Keep the Pn532 instance alive inside the callback.
    return [pn, options](const Bytes& apdu) -> Bytes {
        if (!pn->is_open()) pn->open(options);
        return pn->transport()(apdu);
    };
}

}  // namespace fmcos
