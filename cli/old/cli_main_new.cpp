#include "fmcos/commands.hpp"
#include "fmcos/crypto.hpp"
#include "fmcos/highlevel.hpp"
#include "fmcos/pn532.hpp"
#include "fmcos/transport.hpp"
#include "fmcos/types.hpp"

#include "esp_console.h"
#include "esp_log.h"
#include "linenoise/linenoise.h"

#include <cstring>
#include <cstdio>
#include <cinttypes>
#include <string>
#include <vector>
#include <memory>
#include <algorithm>

using namespace fmcos;

// Global state
static Card g_card;
static std::unique_ptr<Pn532> g_pn532;
static std::string g_backend_name = "pn532";
static bool g_trace_enabled = false;

// Command names for completion
static std::vector<std::string> g_command_names;

// Helper: parse hex string to bytes
static Bytes parse_hex(const char *hex_str) {
    std::string s(hex_str);
    s.erase(std::remove_if(s.begin(), s.end(), ::isspace), s.end());
    Bytes result;
    for (size_t i = 0; i + 1 < s.length(); i += 2) {
        unsigned int byte;
        if (sscanf(s.substr(i, 2).c_str(), "%02x", &byte) == 1) {
            result.push_back(static_cast<uint8_t>(byte));
        }
    }
    return result;
}

static uint32_t parse_u32(const char *str) {
    unsigned int val;
    if (sscanf(str, "%u", &val) == 1) return val;
    if (sscanf(str, "0x%x", &val) == 1) return val;
    return 0;
}

static uint16_t parse_u16(const char *str) {
    return static_cast<uint16_t>(parse_u32(str) & 0xFFFF);
}

static uint8_t parse_u8(const char *str) {
    return static_cast<uint8_t>(parse_u32(str) & 0xFF);
}

// Linenoise completion callback
static void completion_callback(const char *buf, linenoiseCompletions *lc) {
    std::string line(buf);
    size_t space_pos = line.find(' ');
    
    if (space_pos == std::string::npos) {
        // Completing command name
        for (const auto &cmd : g_command_names) {
            if (cmd.rfind(line, 0) == 0) {  // starts with
                linenoiseAddCompletion(lc, cmd.c_str());
            }
        }
    }
    // Could add argument completion here for specific commands
}

// Initialize console with completion
static void init_console() {
    setvbuf(stdin, NULL, _IONBF, 0);
    setvbuf(stdout, NULL, _IONBF, 0);
    
    esp_console_config_t console_config = ESP_CONSOLE_CONFIG_DEFAULT();
    console_config.max_cmdline_length = 256;
    console_config.max_cmdline_args = 32;
    ESP_ERROR_CHECK(esp_console_init(&console_config));
    
    linenoiseSetMultiLine(1);
    linenoiseHistorySetMaxLen(100);
    linenoiseSetCompletionCallback(completion_callback);
    
    // Register help command
    esp_console_register_help_command();
}

// Command implementations
static int cmd_status(int argc, char **argv) {
    (void)argc; (void)argv;
    printf("backend=%s\n", g_backend_name.c_str());
    printf("trace=%s\n", g_trace_enabled ? "on" : "off");
    return 0;
}

static int cmd_trace(int argc, char **argv) {
    if (argc > 1) {
        if (strcmp(argv[1], "on") == 0) {
            g_trace_enabled = true;
            g_card.set_trace([](bool outgoing, const Bytes &apdu) {
                printf("[APDU %s] %s\n", outgoing ? ">>" : "<<", to_hex(apdu, true, true).c_str());
            });
        } else {
            g_trace_enabled = false;
            g_card.clear_trace();
        }
    }
    printf("trace=%s\n", g_trace_enabled ? "on" : "off");
    return 0;
}

static int cmd_backend(int argc, char **argv) {
    if (argc < 2) {
        printf("用法: backend pn532\n");
        return 1;
    }
    
    if (strcmp(argv[1], "pn532") != 0) {
        printf("仅支持 pn532 后端\n");
        return 1;
    }
    
    try {
        if (!g_pn532) {
            g_pn532 = std::make_unique<Pn532>();
        }
        
        Pn532::Options opt;
        g_pn532->open(opt);
        g_pn532->sam_configuration();
        g_card.set_transport(g_pn532->transport());
        g_backend_name = "pn532";
        
        auto uids = g_pn532->list_passive_targets();
        printf("PN532 已打开, targets=%zu\n", uids.size());
        return 0;
    } catch (const std::exception &e) {
        printf("backend 错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_apdu(int argc, char **argv) {
    if (argc < 2) {
        printf("用法: apdu <hex>\n");
        return 1;
    }
    
    try {
        Bytes apdu = parse_hex(argv[1]);
        ApduResponse resp = g_card.transmit(apdu);
        if (!resp.data.empty()) {
            printf("数据: %s\n", to_hex(resp.data).c_str());
        }
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_raw(int argc, char **argv) {
    if (argc < 5) {
        printf("用法: raw <cla> <ins> <p1> <p2> [data-hex] [le]\n");
        return 1;
    }
    
    try {
        uint8_t cla = parse_u8(argv[1]);
        uint8_t ins = parse_u8(argv[2]);
        uint8_t p1 = parse_u8(argv[3]);
        uint8_t p2 = parse_u8(argv[4]);
        Bytes data;
        std::optional<uint8_t> le;
        
        if (argc > 5) data = parse_hex(argv[5]);
        if (argc > 6) le = parse_u8(argv[6]);
        
        ApduResponse resp = g_card.send(cla, ins, p1, p2, data, le);
        if (!resp.data.empty()) {
            printf("数据: %s\n", to_hex(resp.data).c_str());
        }
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_select(int argc, char **argv) {
    if (argc < 2) {
        printf("用法: select <mf|fid <value>|name <ascii>|namehex <hex>>\n");
        return 1;
    }
    
    try {
        SelectResponse resp;
        if (strcmp(argv[1], "mf") == 0) {
            resp = select_mf(g_card);
        } else if (strcmp(argv[1], "fid") == 0 && argc > 2) {
            resp = select_file_id(g_card, parse_u16(argv[2]));
        } else if (strcmp(argv[1], "name") == 0 && argc > 2) {
            resp = select_by_name(g_card, argv[2]);
        } else if (strcmp(argv[1], "namehex") == 0 && argc > 2) {
            resp = select_by_name(g_card, parse_hex(argv[2]));
        } else {
            printf("未知子命令\n");
            return 1;
        }
        
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (!resp.data.empty()) {
            printf("数据: %s\n", to_hex(resp.data).c_str());
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_read(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: read <offset> <length>\n");
        return 1;
    }
    
    try {
        ReadBinaryResponse resp = read_binary(g_card, parse_u16(argv[1]), parse_u8(argv[2]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (resp.ok()) {
            printf("数据: %s\n", to_hex(resp.data).c_str());
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_write(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: write <offset> <hex-data>\n");
        return 1;
    }
    
    try {
        CommandResponse resp = update_binary(g_card, parse_u16(argv[1]), parse_hex(argv[2]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_getchallenge(int argc, char **argv) {
    uint8_t le = (argc > 1) ? parse_u8(argv[1]) : 8;
    try {
        GetChallengeResponse resp = get_challenge(g_card, le);
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (resp.ok()) {
            printf("Challenge: %s\n", to_hex(resp.data).c_str());
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_external(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: external <key-id> <encrypted-hex>\n");
        return 1;
    }
    try {
        ExternalAuthenticateResponse resp = external_authenticate(g_card, parse_u8(argv[1]), parse_hex(argv[2]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_auth(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: auth <key-id> <key-hex>\n");
        return 1;
    }
    try {
        uint8_t key_id = parse_u8(argv[1]);
        Bytes key = parse_hex(argv[2]);
        auto challenge_resp = get_challenge(g_card, 8);
        if (!challenge_resp.ok()) {
            printf("获取挑战失败: %04X\n", challenge_resp.sw());
            return 1;
        }
        Bytes encrypted;
        if (key.size() >= 8) {
            encrypted = des_encrypt_block(Bytes(key.begin(), key.begin() + 8), challenge_resp.data);
        } else {
            printf("密钥长度不足\n");
            return 1;
        }
        auto auth_resp = external_authenticate(g_card, key_id, encrypted);
        printf("SW: %04X %s\n", auth_resp.sw(), status_word_name(auth_resp.sw()).c_str());
        return auth_resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_internal(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: internal <key-id> <challenge-hex>\n");
        return 1;
    }
    try {
        InternalAuthenticateResponse resp = internal_authenticate(g_card, InternalAuthMode::Encrypt, parse_u8(argv[1]), parse_hex(argv[2]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (resp.ok()) {
            printf("响应: %s\n", to_hex(resp.data).c_str());
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_readrecord(int argc, char **argv) {
    if (argc < 2) {
        printf("用法: readrecord <record-no>\n");
        return 1;
    }
    try {
        ReadRecordResponse resp = read_record(g_card, parse_u8(argv[1]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (resp.ok()) {
            printf("数据: %s\n", to_hex(resp.data).c_str());
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_updaterecord(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: updaterecord <record-no> <hex-data>\n");
        return 1;
    }
    try {
        UpdateRecordResponse resp = update_record(g_card, parse_u8(argv[1]), 0, RecordSearchMode::RecordNumber, parse_hex(argv[2]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_appendrecord(int argc, char **argv) {
    if (argc < 2) {
        printf("用法: appendrecord <hex-data>\n");
        return 1;
    }
    try {
        AppendRecordResponse resp = append_record(g_card, parse_hex(argv[1]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_verifypin(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: verifypin <key-id> <pin-hex>\n");
        return 1;
    }
    try {
        VerifyPinResponse resp = verify_pin(g_card, parse_u8(argv[1]), parse_hex(argv[2]));
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (!resp.ok() && resp.verify_failed()) {
            printf("剩余尝试次数: %d\n", resp.remaining_tries());
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_erase(int argc, char **argv) {
    (void)argc; (void)argv;
    try {
        EraseDfResponse resp = erase_df(g_card);
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_createdf(int argc, char **argv) {
    if (argc < 2) {
        printf("用法: createdf <fid-hex>\n");
        return 1;
    }
    try {
        CreateFileResponse resp = create_df(g_card, parse_u16(argv[1]), 0xFFFF, 0, 0, 0, Bytes{});
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_createbin(int argc, char **argv) {
    if (argc < 3) {
        printf("用法: createbin <fid-hex> <size>\n");
        return 1;
    }
    try {
        CreateFileResponse resp = create_binary_file(g_card, parse_u16(argv[1]), parse_u16(argv[2]), 0, 0, 0, 0);
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_createrec(int argc, char **argv) {
    if (argc < 4) {
        printf("用法: createrec <fid-hex> <record-count> <record-size>\n");
        return 1;
    }
    try {
        CreateFileResponse resp = create_record_file(g_card, parse_u16(argv[1]), FileType::VariableRecord,
                                                      parse_u8(argv[2]), parse_u8(argv[3]), 0, 0);
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}

static int cmd_getbalance(int argc, char **argv) {
    (void)argc; (void)argv;
    try {
        GetBalanceResponse resp = get_balance(g_card, WalletType::ED);
        printf("SW: %04X %s\n", resp.sw(), status_word_name(resp.sw()).c_str());
        if (resp.ok()) {
            printf("余额: %" PRIu32 "\n", resp.balance);
        }
        return resp.ok() ? 0 : 1;
    } catch (const std::exception &e) {
        printf("错误: %s\n", e.what());
        return 1;
    }
}


// Register all commands
static void register_commands() {
    const esp_console_cmd_t cmds[] = {
        {
            .command = "status",
            .help = "显示当前后端和跟踪状态",
            .hint = NULL,
            .func = &cmd_status,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "trace",
            .help = "打开/关闭 APDU 跟踪",
            .hint = " [on|off]",
            .func = &cmd_trace,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "backend",
            .help = "切换到 pn532 后端",
            .hint = " pn532",
            .func = &cmd_backend,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "apdu",
            .help = "发送原始 APDU 命令",
            .hint = " <hex>",
            .func = &cmd_apdu,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "raw",
            .help = "发送 APDU (指定 CLA INS P1 P2)",
            .hint = " <cla> <ins> <p1> <p2> [data] [le]",
            .func = &cmd_raw,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "select",
            .help = "选择文件或目录",
            .hint = " <mf|fid|name|namehex> [value]",
            .func = &cmd_select,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "read",
            .help = "读取二进制文件内容 (READ BINARY)",
            .hint = " <offset> <length>",
            .func = &cmd_read,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "write",
            .help = "写入二进制文件 (UPDATE BINARY)",
            .hint = " <offset> <hex-data>",
            .func = &cmd_write,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "getchallenge",
            .help = "获取随机挑战 (GET CHALLENGE)",
            .hint = " [length]",
            .func = &cmd_getchallenge,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "external",
            .help = "外部认证 (EXTERNAL AUTHENTICATE)",
            .hint = " <key-id> <encrypted-hex>",
            .func = &cmd_external,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "auth",
            .help = "自动外部认证（自动获取挑战）",
            .hint = " <key-id> <key-hex>",
            .func = &cmd_auth,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "internal",
            .help = "内部认证 (INTERNAL AUTHENTICATE)",
            .hint = " <key-id> <challenge-hex>",
            .func = &cmd_internal,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "readrecord",
            .help = "读取记录 (READ RECORD)",
            .hint = " <record-no>",
            .func = &cmd_readrecord,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "updaterecord",
            .help = "更新记录 (UPDATE RECORD)",
            .hint = " <record-no> <hex-data>",
            .func = &cmd_updaterecord,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "appendrecord",
            .help = "追加记录 (APPEND RECORD)",
            .hint = " <hex-data>",
            .func = &cmd_appendrecord,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "verifypin",
            .help = "验证 PIN 码 (VERIFY)",
            .hint = " <key-id> <pin-hex>",
            .func = &cmd_verifypin,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "erase",
            .help = "擦除当前 DF (ERASE)",
            .hint = NULL,
            .func = &cmd_erase,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "createdf",
            .help = "创建目录文件 (CREATE DF)",
            .hint = " <fid-hex>",
            .func = &cmd_createdf,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "createbin",
            .help = "创建二进制文件 (CREATE BINARY)",
            .hint = " <fid-hex> <size>",
            .func = &cmd_createbin,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "createrec",
            .help = "创建记录文件 (CREATE RECORD FILE)",
            .hint = " <fid-hex> <count> <size>",
            .func = &cmd_createrec,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
        {
            .command = "getbalance",
            .help = "获取电子钱包余额 (GET BALANCE)",
            .hint = NULL,
            .func = &cmd_getbalance,
            .argtable = NULL,
            .func_w_context = NULL,
            .context = NULL
        },
    };
    
    // Build command name list for completion
    g_command_names.clear();
    for (size_t i = 0; i < sizeof(cmds) / sizeof(cmds[0]); i++) {
        ESP_ERROR_CHECK(esp_console_cmd_register(&cmds[i]));
        g_command_names.push_back(cmds[i].command);
    }
}

int cli_main() {
    
    init_console();
    register_commands();
    
    printf("\n");
    printf("═══════════════════════════════════════════════════════════\n");
    printf("  FMCOS CLI - FM CPU 卡命令行工具\n");
    printf("  后端: %s\n", g_backend_name.c_str());
    printf("═══════════════════════════════════════════════════════════\n");
    printf("\n");
    printf("共 %zu 条命令可用\n", g_command_names.size());
    printf("输入 'help' 查看所有命令，'help <命令>' 查看命令用法\n");
    printf("Tab 键可自动补全命令，输入 'quit' 或按 Ctrl+D 退出\n");
    printf("\n");
    
    // Try to initialize backend
    char *init_args[] = {const_cast<char*>("backend"), const_cast<char*>("pn532"), NULL};
    cmd_backend(2, init_args);
    
    const char *prompt = "fmcos> ";
    char *line;
    
    while ((line = linenoise(prompt)) != NULL) {
        if (strlen(line) > 0) {
            linenoiseHistoryAdd(line);
        }
        
        int ret;
        esp_err_t err = esp_console_run(line, &ret);
        if (err == ESP_ERR_NOT_FOUND) {
            printf("未知命令，输入 'help' 查看帮助\n");
        } else if (err == ESP_ERR_INVALID_ARG) {
            // Command was empty
        } else if (err == ESP_OK && ret != ESP_OK) {
            printf("命令失败: 0x%x\n", ret);
        }
        
        linenoiseFree(line);
    }
    
    return 0;
}
