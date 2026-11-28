/**
CORREZIONE DA APPLICARE


Un piccolo ritocco consigliato anche in npu-openai-server.cpp

Dai calcoli visti in kvmanager.hpp:123 (ctx_size - variant), con prompt_ar128 sul bucket cl4096 il cache_budget reale di Genie è 4096 - 128 = 3968 token.
Appena confermi che col JSON sopra il bug al turno 3 è sparito, ti consiglio di cambiare la riga safe_limit in npu-openai-server.cpp da 64 a 160 (4096 - 160 = 3936): così lo sliding-window del nostro server taglierà sempre sui confini puliti dei messaggi prima di arrivare a 3968, e il sliding-window di Genie non si attiverà mai durante una risposta normale (servirà solo a sbloccare il bug di reset()).

Fammi sapere subito come va il test con Alpaca!
**/
#include <algorithm>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <csignal>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <mutex>
#include <sstream>
#include <string>
#include <thread>
#include <vector>

#include "httplib.h"
#include "json.hpp"

#include "GenieCommon.h"
#include "GenieDialog.h"
#include "GenieLog.h"
#include "GenieSampler.h"
#include "GenieTokenizer.h"

using json = nlohmann::json;
namespace fs = std::filesystem;

namespace {

httplib::Server* g_server = nullptr;
std::mutex g_log_mutex;

void signal_handler(int sig) {
    std::cerr << "\n[Server] Segnale ricevuto (" << sig << "), arresto in corso..." << std::endl;
    if (g_server) {
        g_server->stop();
    }
}

void genie_log_callback(const GenieLog_Handle_t /*handle*/,
                        const char* fmt,
                        GenieLog_Level_t level,
                        uint64_t /*timestamp*/,
                        va_list args) {
    if (!fmt) return;
    std::lock_guard<std::mutex> lock(g_log_mutex);
    const char* lvl = "LOG";
    switch (level) {
        case GENIE_LOG_LEVEL_ERROR: lvl = "ERR"; break;
        case GENIE_LOG_LEVEL_WARN: lvl = "WRN"; break;
        case GENIE_LOG_LEVEL_INFO: lvl = "INF"; break;
        case GENIE_LOG_LEVEL_VERBOSE: lvl = "VRB"; break;
    }
    std::fprintf(stderr, "[Genie/%s] ", lvl);
    std::vfprintf(stderr, fmt, args);
    std::size_t len = std::strlen(fmt);
    if (len == 0 || fmt[len - 1] != '\n') {
        std::fputc('\n', stderr);
    }
    std::fflush(stderr);
}

template <typename T>
T json_opt(const json& obj, const char* key, const T& def_val) {
    if (!obj.is_object() || !obj.contains(key) || obj[key].is_null()) {
        return def_val;
    }
    try {
        return obj[key].get<T>();
    } catch (...) {
        return def_val;
    }
}

int64_t unix_timestamp_now() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

std::string make_chat_id() {
    auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                  std::chrono::steady_clock::now().time_since_epoch())
                  .count();
    return "chatcmpl-npu-" + std::to_string(ms);
}

void tokenizer_alloc_cb(const size_t size, const char** allocatedData) {
    if (!allocatedData) return;
    *allocatedData = static_cast<const char*>(std::malloc(size > 0 ? size : 1));
}

struct GenieContext {
    GenieLog_Handle_t logger = nullptr;
    GenieDialog_Handle_t dialog = nullptr;
    GenieTokenizer_Handle_t tokenizer = nullptr;
    GenieSampler_Handle_t sampler = nullptr;
    std::mutex npu_mutex;

    std::string model_id = "qwen3-4b-instruct-2507-npu";
    uint32_t context_size = 4096;

    double default_temp = 0.7;
    double default_top_p = 0.9;
    int32_t default_top_k = 40;
    int32_t default_seed = -1;
};

uint32_t get_kv_occupancy(GenieDialog_Handle_t dialog) {
    if (!dialog) return 0;
    Genie_DataType_t dt = GENIE_DATATYPE_UINT_32;
    Genie_Value_t val{};
    Genie_Status_t st = GenieDialog_getValue(
        dialog, GENIE_DIALOG_PARAM_CONTEXT_OCCUPANCY, nullptr, &dt, &val);
    if (st != GENIE_STATUS_SUCCESS) {
        return 0;
    }
    return val.uint32Value;
}

bool ensure_dialog_reset(GenieContext& ctx, const char* phase) {
    if (!ctx.dialog) return false;
    uint32_t before = get_kv_occupancy(ctx.dialog);
    Genie_Status_t st = GenieDialog_reset(ctx.dialog);
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[KV/" << phase << "] ERRORE GenieDialog_reset fallito (status=" << st
                  << ", occ_before=" << before << ")" << std::endl;
        return false;
    }
    uint32_t after = get_kv_occupancy(ctx.dialog);
    if (after != 0) {
        std::cerr << "[KV/" << phase << "] Warning: occupancy post-reset=" << after
                  << " (before=" << before << "), ritento reset..." << std::endl;
        st = GenieDialog_reset(ctx.dialog);
        after = get_kv_occupancy(ctx.dialog);
        if (st != GENIE_STATUS_SUCCESS || after != 0) {
            std::cerr << "[KV/" << phase << "] ERRORE reset persistente (status=" << st
                      << ", occ=" << after << ")" << std::endl;
            return false;
        }
    }
    return true;
}

uint32_t count_tokens(GenieTokenizer_Handle_t tokenizer, const std::string& text) {
    if (!tokenizer || text.empty()) return 0;
    const int32_t* token_ids = nullptr;
    uint32_t num_tokens = 0;
    Genie_Status_t st = GenieTokenizer_encode(
        tokenizer, text.c_str(), tokenizer_alloc_cb, &token_ids, &num_tokens);
    if (token_ids) {
        std::free(const_cast<int32_t*>(token_ids));
    }
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Tokenizer] GenieTokenizer_encode fallito (status=" << st
                  << ", len=" << text.size() << ")" << std::endl;
        return 0;
    }
    return num_tokens;
}

std::string extract_message_content(const json& msg) {
    std::string out;
    if (msg.contains("content") && !msg["content"].is_null()) {
        const auto& content = msg["content"];
        if (content.is_string()) {
            out = content.get<std::string>();
        } else if (content.is_array()) {
            for (const auto& part : content) {
                if (part.is_object() &&
                    json_opt<std::string>(part, "type", "") == "text" &&
                    part.contains("text") && part["text"].is_string()) {
                    if (!out.empty()) out += "\n";
                    out += part["text"].get<std::string>();
                }
            }
        } else {
            out = content.dump(-1, ' ', false, json::error_handler_t::replace);
        }
    }

    if (msg.contains("tool_calls") && msg["tool_calls"].is_array() && !msg["tool_calls"].empty()) {
        for (const auto& tc : msg["tool_calls"]) {
            if (!out.empty()) out += "\n";
            if (tc.contains("function") && tc["function"].is_object()) {
                const auto& fn = tc["function"];
                json call_obj = {
                    {"name", json_opt<std::string>(fn, "name", "")},
                    {"arguments", fn.contains("arguments") ? fn["arguments"] : json::object()}
                };
                if (call_obj["arguments"].is_string()) {
                    try {
                        call_obj["arguments"] = json::parse(call_obj["arguments"].get<std::string>());
                    } catch (...) {
                    }
                }
                out += "<tool_call>\n" +
                       call_obj.dump(-1, ' ', false, json::error_handler_t::replace) +
                       "\n</tool_call>";
            } else {
                out += "<tool_call>\n" +
                       tc.dump(-1, ' ', false, json::error_handler_t::replace) +
                       "\n</tool_call>";
            }
        }
    }
    return out;
}

std::string build_chatml_prompt_from_messages(const std::vector<json>& messages,
                                              const std::string& tools_instruction) {
    std::ostringstream oss;
    std::string pending_tools = tools_instruction;
    bool has_system = false;

    for (const auto& m : messages) {
        std::string role = json_opt<std::string>(m, "role", "user");
        if (role == "developer") role = "system";

        std::string content = extract_message_content(m);
        if (role == "tool") {
            role = "user";
            content = "<tool_response>\n" + content + "\n</tool_response>";
        }

        if (role == "system") {
            has_system = true;
            if (!pending_tools.empty()) {
                content += pending_tools;
                pending_tools.clear();
            }
        }
        oss << "<|im_start|>" << role << "\n" << content << "<|im_end|>\n";
    }

    if (!has_system && !pending_tools.empty()) {
        std::string sys_block = "<|im_start|>system\nYou are a helpful assistant." +
                                pending_tools + "<|im_end|>\n";
        return sys_block + oss.str() + "<|im_start|>assistant\n";
    }

    oss << "<|im_start|>assistant\n";
    return oss.str();
}

void strip_stop_sequences(std::string& text, const std::vector<std::string>& stops) {
    for (const auto& s : stops) {
        if (s.empty()) continue;
        size_t pos = text.find(s);
        if (pos != std::string::npos) {
            text.erase(pos);
        }
    }
}

void apply_sampler(GenieContext& ctx, double temp, double top_p, int32_t top_k, int32_t seed) {
    if (!ctx.sampler) return;

    if (temp <= 0.001) {
        temp = 0.01;
        top_k = 1;
        top_p = 1.0;
    } else {
        if (temp > 2.0) temp = 2.0;
        if (top_p < 0.01) top_p = 0.01;
        if (top_p > 1.0) top_p = 1.0;
        if (top_k < 0) top_k = 40;
    }

    json sampler_cfg = {
        {"sampler", {
            {"version", 1},
            {"seed", seed},
            {"temp", temp},
            {"top-k", top_k},
            {"top-p", top_p}
        }}
    };

    GenieSamplerConfig_Handle_t sc_handle = nullptr;
    Genie_Status_t st = GenieSamplerConfig_createFromJson(sampler_cfg.dump().c_str(), &sc_handle);
    if (st != GENIE_STATUS_SUCCESS || !sc_handle) {
        std::cerr << "[Sampler] Warning: GenieSamplerConfig_createFromJson fallito (status=" << st << ")" << std::endl;
        return;
    }

    st = GenieSampler_applyConfig(ctx.sampler, sc_handle);
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Sampler] Warning: GenieSampler_applyConfig fallito (status=" << st << ")" << std::endl;
    }
    GenieSamplerConfig_free(sc_handle);
}

void apply_stop_sequences(GenieContext& ctx, const std::vector<std::string>& stops) {
    json stop_cfg = {{"stop-sequence", stops}};
    Genie_Status_t st = GenieDialog_setStopSequence(ctx.dialog, stop_cfg.dump().c_str());
    if (st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[StopSeq] Warning: GenieDialog_setStopSequence fallito (status=" << st << ")" << std::endl;
    }
}

void prepare_dialog(GenieContext& ctx,
                    double temp,
                    double top_p,
                    int32_t top_k,
                    int32_t seed,
                    const std::vector<std::string>& stops,
                    uint32_t max_gen_tokens) {
    uint32_t occ = get_kv_occupancy(ctx.dialog);
    if (occ != 0) {
        std::cerr << "[KV/Pre] Occupancy residua trovata (" << occ << "), eseguo reset..." << std::endl;
        ensure_dialog_reset(ctx, "pre");
    }
    apply_sampler(ctx, temp, top_p, top_k, seed);
    apply_stop_sequences(ctx, stops);
    Genie_Status_t max_st = GenieDialog_setMaxNumTokens(ctx.dialog, max_gen_tokens);
    if (max_st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Dialog] Warning: GenieDialog_setMaxNumTokens(" << max_gen_tokens
                  << ") fallito (status=" << max_st << ")" << std::endl;
    }
}

size_t trailing_incomplete_utf8_len(const std::string& s) {
    if (s.empty()) return 0;
    size_t n = s.size();
    size_t i = n;
    size_t back = 0;
    while (i > 0 && back < 4) {
        --i;
        ++back;
        unsigned char c = static_cast<unsigned char>(s[i]);
        if ((c & 0x80) == 0) {
            return 0;  // ASCII completo
        }
        if ((c & 0xC0) != 0x80) {
            size_t expected = 1;
            if ((c & 0xE0) == 0xC0) expected = 2;
            else if ((c & 0xF0) == 0xE0) expected = 3;
            else if ((c & 0xF8) == 0xF0) expected = 4;
            else return 0;
            return (back < expected) ? back : 0;
        }
    }
    return 0;
}

size_t matching_stop_prefix_len(const std::string& buf, const std::vector<std::string>& stops) {
    size_t max_keep = 0;
    for (const auto& s : stops) {
        if (s.empty()) continue;
        size_t max_check = std::min(buf.size(), s.size() - 1);
        for (size_t k = max_check; k > 0; --k) {
            if (buf.compare(buf.size() - k, k, s, 0, k) == 0) {
                if (k > max_keep) max_keep = k;
                break;
            }
        }
    }
    return max_keep;
}

struct QueryStreamState {
    httplib::DataSink* sink = nullptr;
    std::string full_text;
    std::string utf8_carry;
    std::string pending_sse;
    std::vector<std::string> stops;
    std::string finish_reason = "stop";
    std::string chat_id;
    std::string model_id;
    int64_t created_ts = 0;

    uint32_t max_tokens = 4096;
    std::atomic<uint32_t> chunk_count{0};
    std::atomic<bool> abort_requested{false};
    bool stop_hit = false;

    std::mutex cv_mutex;
    std::condition_variable cv;
    bool query_finished = false;
};

bool emit_sse_chunk(httplib::DataSink& sink, const json& payload) {
    std::string line = "data: " + payload.dump(-1, ' ', false, json::error_handler_t::replace) + "\n\n";
    return sink.write(line.data(), line.size());
}

bool emit_sse_delta_text(QueryStreamState& state, const std::string& text) {
    if (text.empty() || !state.sink) return true;
    if (!state.sink->is_writable()) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }
    json delta_chunk = {
        {"id", state.chat_id},
        {"object", "chat.completion.chunk"},
        {"created", state.created_ts},
        {"model", state.model_id},
        {"choices", json::array({
            {
                {"index", 0},
                {"delta", {{"content", text}}},
                {"finish_reason", nullptr}
            }
        })}
    };
    if (!emit_sse_chunk(*state.sink, delta_chunk)) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

void genie_query_callback(const char* response,
                          const GenieDialog_SentenceCode_t sentenceCode,
                          const void* userData) {
    auto* state = const_cast<QueryStreamState*>(static_cast<const QueryStreamState*>(userData));
    if (!state) return;

    if (sentenceCode == GENIE_DIALOG_SENTENCE_ABORT) {
        state->abort_requested.store(true, std::memory_order_release);
        return;
    }

    if (state->stop_hit || state->abort_requested.load(std::memory_order_acquire)) {
        return;
    }

    if (response != nullptr && response[0] != '\0') {
        std::string chunk(response);
        state->chunk_count.fetch_add(1, std::memory_order_relaxed);

        if (state->sink != nullptr) {
            std::string combined = std::move(state->utf8_carry);
            combined += chunk;
            state->utf8_carry.clear();

            size_t incomplete = trailing_incomplete_utf8_len(combined);
            if (incomplete > 0) {
                state->utf8_carry = combined.substr(combined.size() - incomplete);
                combined.erase(combined.size() - incomplete);
            }

            state->pending_sse += combined;

            size_t earliest_stop = std::string::npos;
            for (const auto& s : state->stops) {
                if (s.empty()) continue;
                size_t pos = state->pending_sse.find(s);
                if (pos != std::string::npos && pos < earliest_stop) {
                    earliest_stop = pos;
                }
            }

            if (earliest_stop != std::string::npos) {
                std::string to_send = state->pending_sse.substr(0, earliest_stop);
                state->pending_sse.clear();
                state->utf8_carry.clear();
                state->full_text += to_send;
                state->stop_hit = true;
                emit_sse_delta_text(*state, to_send);
                return;
            }

            size_t keep = matching_stop_prefix_len(state->pending_sse, state->stops);
            if (state->pending_sse.size() > keep) {
                size_t send_len = state->pending_sse.size() - keep;
                std::string to_send = state->pending_sse.substr(0, send_len);
                state->pending_sse.erase(0, send_len);
                state->full_text += to_send;
                if (!emit_sse_delta_text(*state, to_send)) {
                    return;
                }
            }
        } else {
            state->full_text += chunk;
        }
    }

    if (sentenceCode == GENIE_DIALOG_SENTENCE_END && state->sink != nullptr && !state->stop_hit) {
        if (!state->utf8_carry.empty()) {
            state->pending_sse += state->utf8_carry;
            state->utf8_carry.clear();
        }
        if (!state->pending_sse.empty()) {
            strip_stop_sequences(state->pending_sse, state->stops);
            if (!state->pending_sse.empty()) {
                state->full_text += state->pending_sse;
                emit_sse_delta_text(*state, state->pending_sse);
            }
            state->pending_sse.clear();
        }
    }
}

void set_cors_headers(httplib::Response& res) {
    res.set_header("Access-Control-Allow-Origin", "*");
    res.set_header("Access-Control-Allow-Headers", "Content-Type, Authorization, X-Requested-With");
    res.set_header("Access-Control-Allow-Methods", "GET, POST, OPTIONS");
}

json make_openai_error(const std::string& message, const std::string& type, const std::string& code) {
    return {
        {"error", {
            {"message", message},
            {"type", type},
            {"param", nullptr},
            {"code", code}
        }}
    };
}

}  // namespace

int main(int argc, char* argv[]) {
    std::setvbuf(stdout, nullptr, _IONBF, 0);
    std::setvbuf(stderr, nullptr, _IONBF, 0);

    std::string config_arg = (argc > 1) ? argv[1] : "genie_config.json";
    int port = (argc > 2) ? std::stoi(argv[2]) : 8080;
    std::string model_id = (argc > 3) ? argv[3] : "qwen3-4b-instruct-2507-npu";

    fs::path cfg_path(config_arg);
    if (cfg_path.has_parent_path()) {
        std::error_code ec;
        fs::current_path(cfg_path.parent_path(), ec);
        if (ec) {
            std::cerr << "[Init] Impossibile spostarsi in " << cfg_path.parent_path() << ": "
                      << ec.message() << std::endl;
            return 1;
        }
        cfg_path = cfg_path.filename();
    }

    std::ifstream cfg_file(cfg_path);
    if (!cfg_file.is_open()) {
        std::cerr << "[Init] File di configurazione non trovato: " << cfg_path << std::endl;
        return 1;
    }

    std::stringstream cfg_buf;
    cfg_buf << cfg_file.rdbuf();
    std::string config_json_str = cfg_buf.str();

    GenieContext ctx;
    ctx.model_id = model_id;

    try {
        json cfg_json = json::parse(config_json_str);
        if (cfg_json.contains("dialog")) {
            const auto& d = cfg_json["dialog"];
            if (d.contains("context")) {
                ctx.context_size = json_opt<uint32_t>(d["context"], "size", 4096);
            }
            if (d.contains("sampler")) {
                const auto& s = d["sampler"];
                ctx.default_temp = json_opt<double>(s, "temp", 0.7);
                ctx.default_top_p = json_opt<double>(s, "top-p", 0.9);
                ctx.default_top_k = json_opt<int32_t>(s, "top-k", 40);
                ctx.default_seed = json_opt<int32_t>(s, "seed", -1);
            }
        }
    } catch (const std::exception& e) {
        std::cerr << "[Init] JSON config non valido: " << e.what() << std::endl;
        return 1;
    }

    std::cout << "[Init] Genie C API Version: "
              << Genie_getApiMajorVersion() << "."
              << Genie_getApiMinorVersion() << "."
              << Genie_getApiPatchVersion() << std::endl;
    std::cout << "[Init] Caricamento modello NPU da " << fs::current_path() << "/" << cfg_path
              << " (context=" << ctx.context_size << ")..." << std::endl;

    auto t0 = std::chrono::steady_clock::now();

    Genie_Status_t log_st = GenieLog_create(nullptr, genie_log_callback, GENIE_LOG_LEVEL_WARN, &ctx.logger);
    if (log_st != GENIE_STATUS_SUCCESS) {
        std::cerr << "[Init] Note: GenieLog_create non attivato (status=" << log_st << ")" << std::endl;
        ctx.logger = nullptr;
    }

    GenieDialogConfig_Handle_t dialog_cfg = nullptr;
    Genie_Status_t st = GenieDialogConfig_createFromJson(config_json_str.c_str(), &dialog_cfg);
    if (st != GENIE_STATUS_SUCCESS || !dialog_cfg) {
        std::cerr << "[Init] GenieDialogConfig_createFromJson fallito: " << st << std::endl;
        return 1;
    }

    if (ctx.logger) {
        Genie_Status_t bl_st = GenieDialogConfig_bindLogger(dialog_cfg, ctx.logger);
        if (bl_st != GENIE_STATUS_SUCCESS) {
            std::cerr << "[Init] Warning: bindLogger fallito: " << bl_st << std::endl;
        }
    }

    st = GenieDialog_create(dialog_cfg, &ctx.dialog);
    GenieDialogConfig_free(dialog_cfg);
    if (st != GENIE_STATUS_SUCCESS || !ctx.dialog) {
        std::cerr << "[Init] GenieDialog_create fallito: " << st << std::endl;
        return 1;
    }

    st = GenieDialog_getTokenizer(ctx.dialog, &ctx.tokenizer);
    if (st != GENIE_STATUS_SUCCESS || !ctx.tokenizer) {
        std::cerr << "[Init] Warning: GenieDialog_getTokenizer fallito: " << st << std::endl;
    }

    st = GenieDialog_getSampler(ctx.dialog, &ctx.sampler);
    if (st != GENIE_STATUS_SUCCESS || !ctx.sampler) {
        std::cerr << "[Init] Warning: GenieDialog_getSampler fallito: " << st << std::endl;
    }

    auto t1 = std::chrono::steady_clock::now();
    auto init_ms = std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count();
    std::cout << "[Init] Modello NPU residente pronto in " << init_ms << " ms!" << std::endl;

    httplib::Server svr;
    g_server = &svr;

    std::signal(SIGINT, signal_handler);
    std::signal(SIGTERM, signal_handler);

    svr.new_task_queue = [] { return new httplib::ThreadPool(4); };
    svr.set_read_timeout(300, 0);
    svr.set_write_timeout(300, 0);

    svr.set_logger([](const httplib::Request& req, const httplib::Response& res) {
        std::cout << "[HTTP] " << req.remote_addr << " \"" << req.method << " " << req.path
                  << "\" -> " << res.status << std::endl;
    });

    svr.set_exception_handler([](const httplib::Request& req, httplib::Response& res, std::exception_ptr ep) {
        std::string err = "unknown";
        try {
            if (ep) std::rethrow_exception(ep);
        } catch (const std::exception& e) {
            err = e.what();
        } catch (...) {
        }
        std::cerr << "[HTTP Exception] " << req.method << " " << req.path << ": " << err << std::endl;
        set_cors_headers(res);
        res.status = 500;
        res.set_content(make_openai_error(err, "server_error", "internal_error").dump(), "application/json");
    });

    svr.Options(".*", [](const httplib::Request&, httplib::Response& res) {
        set_cors_headers(res);
        res.status = 204;
    });

    svr.Get("/health", [&ctx](const httplib::Request&, httplib::Response& res) {
        set_cors_headers(res);
        uint32_t occ = 0;
        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);
            occ = get_kv_occupancy(ctx.dialog);
        }
        json out = {
            {"status", "ok"},
            {"model", ctx.model_id},
            {"context_size", ctx.context_size},
            {"kv_occupancy", occ}
        };
        res.set_content(out.dump(), "application/json");
    });

    svr.Get("/v1/models", [&ctx](const httplib::Request&, httplib::Response& res) {
        set_cors_headers(res);
        json out = {
            {"object", "list"},
            {"data", json::array({
                {
                    {"id", ctx.model_id},
                    {"object", "model"},
                    {"created", 1700000000},
                    {"owned_by", "qualcomm-hexagon-v75"}
                }
            })}
        };
        res.set_content(out.dump(), "application/json");
    });

    svr.Post("/v1/chat/completions", [&ctx](const httplib::Request& req, httplib::Response& res) {
        set_cors_headers(res);

        json req_json;
        try {
            req_json = json::parse(req.body);
        } catch (const std::exception& e) {
            std::cerr << "[400] JSON parse error: " << e.what() << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error(std::string("JSON non valido: ") + e.what(), "invalid_request_error", "invalid_json").dump(),
                "application/json");
            return;
        }

        if (!req_json.contains("messages") || !req_json["messages"].is_array() ||
            req_json["messages"].empty()) {
            std::cerr << "[400] 'messages' mancante o vuoto" << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error("Il campo 'messages' deve essere un array non vuoto.", "invalid_request_error", "invalid_messages").dump(),
                "application/json");
            return;
        }

        bool stream = json_opt<bool>(req_json, "stream", false);
        bool include_usage = false;
        if (req_json.contains("stream_options") && req_json["stream_options"].is_object()) {
            include_usage = json_opt<bool>(req_json["stream_options"], "include_usage", false);
        }

        double temp = json_opt<double>(req_json, "temperature", ctx.default_temp);
        double top_p = json_opt<double>(req_json, "top_p", ctx.default_top_p);
        int32_t top_k = json_opt<int32_t>(req_json, "top_k", ctx.default_top_k);
        int32_t seed = json_opt<int32_t>(req_json, "seed", ctx.default_seed);

        std::vector<std::string> stops = {"<|im_end|>", "<|endoftext|>"};
        if (req_json.contains("stop") && !req_json["stop"].is_null()) {
            if (req_json["stop"].is_string()) {
                std::string s = req_json["stop"].get<std::string>();
                if (!s.empty()) stops.push_back(s);
            } else if (req_json["stop"].is_array()) {
                for (const auto& item : req_json["stop"]) {
                    if (item.is_string()) {
                        std::string s = item.get<std::string>();
                        if (!s.empty()) stops.push_back(s);
                    }
                }
            }
        }

        const uint32_t safe_limit = (ctx.context_size > 64) ? (ctx.context_size - 64) : ctx.context_size;

        uint32_t requested_max = safe_limit;
        bool explicit_max = false;
        if (req_json.contains("max_tokens") && req_json["max_tokens"].is_number_integer()) {
            int64_t v = req_json["max_tokens"].get<int64_t>();
            if (v > 0) {
                requested_max = static_cast<uint32_t>(v);
                explicit_max = true;
            }
        } else if (req_json.contains("max_completion_tokens") &&
                   req_json["max_completion_tokens"].is_number_integer()) {
            int64_t v = req_json["max_completion_tokens"].get<int64_t>();
            if (v > 0) {
                requested_max = static_cast<uint32_t>(v);
                explicit_max = true;
            }
        }

        const uint32_t target_reply_reserve = explicit_max
            ? std::min<uint32_t>(requested_max, std::min<uint32_t>(1024, safe_limit / 2))
            : std::min<uint32_t>(512, safe_limit / 2);
        const uint32_t max_prompt_budget = (safe_limit > target_reply_reserve)
            ? (safe_limit - target_reply_reserve)
            : (safe_limit - 64);

        bool has_tools = req_json.contains("tools") && req_json["tools"].is_array() &&
                         !req_json["tools"].empty();
        std::string tools_instruction;
        if (has_tools) {
            tools_instruction =
                "\n\n# Available Tools\nYou may call tools when needed using JSON inside <tool_call></tool_call>:\n" +
                req_json["tools"].dump(-1, ' ', false, json::error_handler_t::replace);
        }

        std::vector<json> system_msgs;
        std::vector<json> conv_msgs;
        for (const auto& m : req_json["messages"]) {
            std::string role = json_opt<std::string>(m, "role", "user");
            if (role == "system" || role == "developer") {
                system_msgs.push_back(m);
            } else {
                conv_msgs.push_back(m);
            }
        }

        auto measure_prompt = [&ctx](const std::string& p) -> uint32_t {
            uint32_t t = count_tokens(ctx.tokenizer, p);
            if (t == 0 && !p.empty()) {
                t = static_cast<uint32_t>(p.size() / 3);
                std::cerr << "[Tokenizer] Fallback stima token=" << t << std::endl;
            }
            return t;
        };

        auto assemble_msgs = [&](size_t drop_conv_count) {
            std::vector<json> out = system_msgs;
            if (drop_conv_count < conv_msgs.size()) {
                out.insert(out.end(), conv_msgs.begin() + drop_conv_count, conv_msgs.end());
            } else if (!conv_msgs.empty()) {
                out.push_back(conv_msgs.back());
            }
            return out;
        };

        std::string prompt;
        uint32_t prompt_tokens = 0;
        size_t dropped_turns = 0;

        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);

            prompt = build_chatml_prompt_from_messages(assemble_msgs(0), tools_instruction);
            prompt_tokens = measure_prompt(prompt);

            if (has_tools && prompt_tokens > max_prompt_budget) {
                std::string no_tools_prompt = build_chatml_prompt_from_messages(assemble_msgs(0), "");
                uint32_t no_tools_tok = measure_prompt(no_tools_prompt);
                std::cout << "[Chat] Prompt con tools (" << prompt_tokens
                          << " tok > budget " << max_prompt_budget
                          << "); escludo tools -> " << no_tools_tok << " tok." << std::endl;
                tools_instruction.clear();
                prompt = std::move(no_tools_prompt);
                prompt_tokens = no_tools_tok;
            }

            if (prompt_tokens > max_prompt_budget && conv_msgs.size() > 1) {
                size_t max_drop = conv_msgs.size() - 1;
                for (size_t drop = 1; drop <= max_drop; ++drop) {
                    std::string candidate = build_chatml_prompt_from_messages(assemble_msgs(drop), tools_instruction);
                    uint32_t cand_tok = measure_prompt(candidate);
                    dropped_turns = drop;
                    prompt = std::move(candidate);
                    prompt_tokens = cand_tok;
                    if (prompt_tokens <= max_prompt_budget) {
                        break;
                    }
                }
                std::cout << "[Chat/Window] Rimossi " << dropped_turns
                          << " vecchi messaggi per restare nel contesto (" << prompt_tokens
                          << " / " << max_prompt_budget << " tok)." << std::endl;
            }
        }

        if (prompt_tokens >= safe_limit - 16) {
            std::cerr << "[400] context_length_exceeded: prompt_tokens=" << prompt_tokens
                      << " >= " << (safe_limit - 16) << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error(
                    "Singolo messaggio/system prompt troppo lungo (" + std::to_string(prompt_tokens) +
                        " token su finestra " + std::to_string(ctx.context_size) + ").",
                    "invalid_request_error",
                    "context_length_exceeded")
                    .dump(),
                "application/json");
            return;
        }

        uint32_t remaining_ctx = safe_limit - prompt_tokens;
        uint32_t effective_max_tokens = std::max<uint32_t>(1, std::min(requested_max, remaining_ctx));

        std::cout << "[Chat] stream=" << (stream ? "true" : "false")
                  << " prompt_tokens=" << prompt_tokens
                  << " max_gen=" << effective_max_tokens
                  << " dropped=" << dropped_turns
                  << " body_bytes=" << req.body.size() << std::endl;

        std::string chat_id = make_chat_id();
        int64_t created_ts = unix_timestamp_now();

        if (stream) {
            res.set_header("Cache-Control", "no-cache");
            res.set_header("Connection", "keep-alive");

            res.set_chunked_content_provider(
                "text/event-stream",
                [&ctx, prompt, stops, temp, top_p, top_k, seed, prompt_tokens, effective_max_tokens,
                 chat_id, created_ts, include_usage](size_t /*offset*/, httplib::DataSink& sink) {
                    std::lock_guard<std::mutex> lock(ctx.npu_mutex);

                    prepare_dialog(ctx, temp, top_p, top_k, seed, stops, effective_max_tokens);

                    json role_chunk = {
                        {"id", chat_id},
                        {"object", "chat.completion.chunk"},
                        {"created", created_ts},
                        {"model", ctx.model_id},
                        {"choices", json::array({
                            {
                                {"index", 0},
                                {"delta", {{"role", "assistant"}, {"content", ""}}},
                                {"finish_reason", nullptr}
                            }
                        })}
                    };
                    if (!emit_sse_chunk(sink, role_chunk)) {
                        return false;
                    }

                    QueryStreamState state;
                    state.sink = &sink;
                    state.stops = stops;
                    state.chat_id = chat_id;
                    state.model_id = ctx.model_id;
                    state.created_ts = created_ts;
                    state.max_tokens = effective_max_tokens;

                    std::thread watcher([&]() {
                        bool abort_sent = false;
                        std::unique_lock<std::mutex> lk(state.cv_mutex);
                        while (!state.query_finished) {
                            bool client_gone = !sink.is_writable();
                            if (!abort_sent &&
                                (client_gone || state.abort_requested.load(std::memory_order_acquire))) {
                                GenieDialog_signal(ctx.dialog, GENIE_DIALOG_ACTION_ABORT);
                                abort_sent = true;
                            }
                            state.cv.wait_for(lk, std::chrono::milliseconds(20));
                        }
                    });

                    Genie_Status_t q_st = GenieDialog_query(
                        ctx.dialog,
                        prompt.c_str(),
                        GENIE_DIALOG_SENTENCE_COMPLETE,
                        genie_query_callback,
                        &state);

                    {
                        std::lock_guard<std::mutex> lk(state.cv_mutex);
                        state.query_finished = true;
                    }
                    state.cv.notify_all();
                    watcher.join();

                    if (!state.stop_hit && sink.is_writable()) {
                        if (!state.utf8_carry.empty()) {
                            state.pending_sse += state.utf8_carry;
                            state.utf8_carry.clear();
                        }
                        if (!state.pending_sse.empty()) {
                            strip_stop_sequences(state.pending_sse, state.stops);
                            if (!state.pending_sse.empty()) {
                                state.full_text += state.pending_sse;
                                emit_sse_delta_text(state, state.pending_sse);
                            }
                            state.pending_sse.clear();
                        }
                    }

                    uint32_t occ_post_query = get_kv_occupancy(ctx.dialog);
                    if (q_st != GENIE_STATUS_SUCCESS && q_st != GENIE_STATUS_WARNING_ABORTED) {
                        std::cerr << "[Query/SSE] Errore status=" << q_st
                                  << " kv_occ=" << occ_post_query
                                  << " prompt_tok=" << prompt_tokens
                                  << " max_gen=" << effective_max_tokens << std::endl;
                    }

                    strip_stop_sequences(state.full_text, state.stops);
                    uint32_t completion_tokens = count_tokens(ctx.tokenizer, state.full_text);
                    if (completion_tokens == 0) {
                        completion_tokens = state.chunk_count.load();
                    }
                    if (completion_tokens >= effective_max_tokens && !state.stop_hit) {
                        state.finish_reason = "length";
                    }

                    ensure_dialog_reset(ctx, "post-sse");

                    std::cout << "[KV/SSE] occ_post_query=" << occ_post_query
                              << " completion_tok=" << completion_tokens
                              << " occ_post_reset=" << get_kv_occupancy(ctx.dialog) << std::endl;

                    if (!sink.is_writable()) {
                        return false;
                    }

                    json end_chunk = {
                        {"id", chat_id},
                        {"object", "chat.completion.chunk"},
                        {"created", created_ts},
                        {"model", ctx.model_id},
                        {"choices", json::array({
                            {
                                {"index", 0},
                                {"delta", json::object()},
                                {"finish_reason", state.finish_reason}
                            }
                        })}
                    };
                    emit_sse_chunk(sink, end_chunk);

                    if (include_usage) {
                        json usage_chunk = {
                            {"id", chat_id},
                            {"object", "chat.completion.chunk"},
                            {"created", created_ts},
                            {"model", ctx.model_id},
                            {"choices", json::array()},
                            {"usage", {
                                {"prompt_tokens", prompt_tokens},
                                {"completion_tokens", completion_tokens},
                                {"total_tokens", prompt_tokens + completion_tokens}
                            }}
                        };
                        emit_sse_chunk(sink, usage_chunk);
                    }

                    const char done_msg[] = "data: [DONE]\n\n";
                    sink.write(done_msg, sizeof(done_msg) - 1);
                    sink.done();
                    return true;
                });
            return;
        }

        QueryStreamState state;
        state.sink = nullptr;
        state.stops = stops;
        state.chat_id = chat_id;
        state.model_id = ctx.model_id;
        state.created_ts = created_ts;
        state.max_tokens = effective_max_tokens;

        uint32_t completion_tokens = 0;
        uint32_t occ_post_query = 0;
        Genie_Status_t q_st = GENIE_STATUS_SUCCESS;

        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);

            prepare_dialog(ctx, temp, top_p, top_k, seed, stops, effective_max_tokens);

            std::thread watcher([&]() {
                bool abort_sent = false;
                std::unique_lock<std::mutex> lk(state.cv_mutex);
                while (!state.query_finished) {
                    if (!abort_sent && state.abort_requested.load(std::memory_order_acquire)) {
                        GenieDialog_signal(ctx.dialog, GENIE_DIALOG_ACTION_ABORT);
                        abort_sent = true;
                    }
                    state.cv.wait_for(lk, std::chrono::milliseconds(20));
                }
            });

            q_st = GenieDialog_query(
                ctx.dialog,
                prompt.c_str(),
                GENIE_DIALOG_SENTENCE_COMPLETE,
                genie_query_callback,
                &state);

            {
                std::lock_guard<std::mutex> lk(state.cv_mutex);
                state.query_finished = true;
            }
            state.cv.notify_all();
            watcher.join();

            occ_post_query = get_kv_occupancy(ctx.dialog);
            strip_stop_sequences(state.full_text, state.stops);
            completion_tokens = count_tokens(ctx.tokenizer, state.full_text);
            if (completion_tokens == 0) {
                completion_tokens = state.chunk_count.load();
            }
            if (completion_tokens >= effective_max_tokens && !state.stop_hit) {
                state.finish_reason = "length";
            }

            ensure_dialog_reset(ctx, "post-sync");

            std::cout << "[KV/Sync] occ_post_query=" << occ_post_query
                      << " completion_tok=" << completion_tokens
                      << " occ_post_reset=" << get_kv_occupancy(ctx.dialog) << std::endl;
        }

        if (q_st != GENIE_STATUS_SUCCESS && q_st != GENIE_STATUS_WARNING_ABORTED) {
            std::cerr << "[Query/Sync] Errore status=" << q_st
                      << " kv_occ=" << occ_post_query << std::endl;
            res.status = 500;
            res.set_content(
                make_openai_error("Errore inferenza Genie (status=" + std::to_string(q_st) + ").",
                                  "server_error", "genie_inference_error")
                    .dump(),
                "application/json");
            return;
        }

        json response_json = {
            {"id", chat_id},
            {"object", "chat.completion"},
            {"created", created_ts},
            {"model", ctx.model_id},
            {"choices", json::array({
                {
                    {"index", 0},
                    {"message", {
                        {"role", "assistant"},
                        {"content", state.full_text}
                    }},
                    {"finish_reason", state.finish_reason}
                }
            })},
            {"usage", {
                {"prompt_tokens", prompt_tokens},
                {"completion_tokens", completion_tokens},
                {"total_tokens", prompt_tokens + completion_tokens}
            }}
        };

        res.set_content(response_json.dump(-1, ' ', false, json::error_handler_t::replace), "application/json");
    });

    std::cout << "[HTTP] Server OpenAI NPU in ascolto su http://0.0.0.0:" << port << std::endl;
    if (!svr.listen("0.0.0.0", port)) {
        std::cerr << "[HTTP] Errore bind sulla porta " << port << std::endl;
        GenieDialog_free(ctx.dialog);
        if (ctx.logger) GenieLog_free(ctx.logger);
        return 1;
    }

    std::cout << "[Shutdown] Rilascio risorse NPU..." << std::endl;
    GenieDialog_free(ctx.dialog);
    if (ctx.logger) GenieLog_free(ctx.logger);
    return 0;
}
