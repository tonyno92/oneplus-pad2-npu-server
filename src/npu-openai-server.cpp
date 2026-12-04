#include <algorithm>
#include <atomic>
#include <cctype>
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
#include <iomanip>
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
std::atomic<uint64_t> g_tool_call_seq{0};

bool is_npu_debug_enabled() {
    static const bool enabled = []() {
        const char* val = std::getenv("NPU_DEBUG");
        if (!val || !val[0]) return false;
        return std::strcmp(val, "1") == 0 ||
               std::strcmp(val, "true") == 0 ||
               std::strcmp(val, "TRUE") == 0 ||
               std::strcmp(val, "yes") == 0;
    }();
    return enabled;
}

std::string compact_preview_for_log(const std::string& s, size_t max_chars) {
    std::string out;
    out.reserve(std::min(s.size(), max_chars + 32));
    auto append_escaped = [&out](const std::string& src, size_t from, size_t len) {
        for (size_t i = from; i < from + len && i < src.size(); ++i) {
            char c = src[i];
            if (c == '\n') out += "\\n";
            else if (c == '\r') out += "\\r";
            else if (c == '\t') out += "\\t";
            else out += c;
        }
    };

    if (s.size() <= max_chars) {
        append_escaped(s, 0, s.size());
        return out;
    }
    size_t head = max_chars / 2;
    size_t tail = max_chars - head;
    append_escaped(s, 0, head);
    out += " ...[+" + std::to_string(s.size() - max_chars) + "B]... ";
    append_escaped(s, s.size() - tail, tail);
    return out;
}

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

std::string make_tool_call_id(size_t index) {
    uint64_t seq = g_tool_call_seq.fetch_add(1, std::memory_order_relaxed) + 1;
    uint64_t now_us = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
    uint64_t mixed = (now_us << 16) ^ (seq * 0x9e3779b97f4a7c15ULL) ^ static_cast<uint64_t>(index);
    std::ostringstream oss;
    oss << "call_" << std::hex << std::setfill('0') << std::setw(16) << mixed;
    return oss.str();
}

std::string trim_ascii_ws(const std::string& s) {
    size_t start = 0;
    while (start < s.size() && std::isspace(static_cast<unsigned char>(s[start]))) {
        ++start;
    }
    size_t end = s.size();
    while (end > start && std::isspace(static_cast<unsigned char>(s[end - 1]))) {
        --end;
    }
    return s.substr(start, end - start);
}

bool is_all_ascii_ws(const std::string& s) {
    for (unsigned char c : s) {
        if (!std::isspace(c)) return false;
    }
    return true;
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

enum class ToolChoiceMode {
    Auto,
    None,
    Required,
    Named
};

struct ParsedToolCall {
    std::string id;
    std::string name;
    std::string arguments;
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

std::string extract_plain_content(const json& msg) {
    std::string out;
    if (!msg.contains("content") || msg["content"].is_null()) {
        return out;
    }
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
    return out;
}

std::string format_tool_call_xml(const json& tc) {
    const json* fn = &tc;
    if (tc.contains("function") && tc["function"].is_object()) {
        fn = &tc["function"];
    }
    if (!fn->is_object() || !fn->contains("name") || !(*fn)["name"].is_string()) {
        return "<tool_call>\n" + tc.dump(-1, ' ', false, json::error_handler_t::replace) + "\n</tool_call>";
    }

    std::string name = (*fn)["name"].get<std::string>();
    std::string args_json_str = "{}";
    if (fn->contains("arguments") && !(*fn)["arguments"].is_null()) {
        const auto& args = (*fn)["arguments"];
        if (args.is_string()) {
            std::string trimmed = trim_ascii_ws(args.get<std::string>());
            if (!trimmed.empty()) {
                json parsed = json::parse(trimmed, nullptr, false);
                if (!parsed.is_discarded()) {
                    args_json_str = parsed.dump(-1, ' ', false, json::error_handler_t::replace);
                } else {
                    args_json_str = json(trimmed).dump(-1, ' ', false, json::error_handler_t::replace);
                }
            }
        } else {
            args_json_str = args.dump(-1, ' ', false, json::error_handler_t::replace);
        }
    }

    return "<tool_call>\n{\"name\": " +
           json(name).dump(-1, ' ', false, json::error_handler_t::replace) +
           ", \"arguments\": " + args_json_str +
           "}\n</tool_call>";
}

std::string build_qwen3_tools_block(const json& tools_array,
                                    ToolChoiceMode choice_mode,
                                    const std::string& forced_tool_name) {
    if (!tools_array.is_array() || tools_array.empty() || choice_mode == ToolChoiceMode::None) {
        return "";
    }

    std::ostringstream oss;
    oss << "# Tools\n\n"
        << "You may call one or more functions to assist with the user query.\n\n"
        << "You are provided with function signatures within <tools></tools> XML tags:\n"
        << "<tools>";
    for (const auto& tool : tools_array) {
        oss << "\n" << tool.dump(-1, ' ', false, json::error_handler_t::replace);
    }
    oss << "\n</tools>\n\n"
        << "For each function call, return a json object with function name and arguments within <tool_call></tool_call> XML tags:\n"
        << "<tool_call>\n"
        << "{\"name\": <function-name>, \"arguments\": <args-json-object>}\n"
        << "</tool_call>\n"
        << "IMPORTANT: Never wrap tool calls in markdown code blocks (```json) and never invent pseudo-syntax like '__Tool call:'. "
        << "Close every JSON object with matching braces and always emit </tool_call>. "
        << "Do not repeat phrases or steps. After emitting </tool_call>, stop immediately and wait for the <tool_response>.";

    if (choice_mode == ToolChoiceMode::Required) {
        oss << "\n\nYou MUST call at least one of the provided tools using <tool_call>...</tool_call>. Do not reply with plain text only.";
    } else if (choice_mode == ToolChoiceMode::Named && !forced_tool_name.empty()) {
        oss << "\n\nYou MUST call the function \"" << forced_tool_name
            << "\" using <tool_call>...</tool_call>. Do not call any other function or reply without calling it.";
    }
    return oss.str();
}

std::string build_chatml_prompt_from_messages(const std::vector<json>& system_msgs,
                                              const std::vector<json>& conv_msgs,
                                              const std::string& tools_block,
                                              const std::string& extra_system_note) {
    std::ostringstream oss;

    if (!tools_block.empty()) {
        oss << "<|im_start|>system\n";
        if (!system_msgs.empty()) {
            std::string first_sys = extract_plain_content(system_msgs[0]);
            if (!first_sys.empty()) {
                oss << first_sys << "\n\n";
            }
        }
        oss << tools_block;
        if (!extra_system_note.empty()) {
            oss << "\n\n" << extra_system_note;
        }
        oss << "<|im_end|>\n";

        for (size_t i = 1; i < system_msgs.size(); ++i) {
            oss << "<|im_start|>system\n" << extract_plain_content(system_msgs[i]) << "<|im_end|>\n";
        }
    } else if (!system_msgs.empty() || !extra_system_note.empty()) {
        if (!system_msgs.empty()) {
            for (size_t i = 0; i < system_msgs.size(); ++i) {
                std::string sys_txt = extract_plain_content(system_msgs[i]);
                if (i == 0 && !extra_system_note.empty()) {
                    if (!sys_txt.empty()) sys_txt += "\n\n";
                    sys_txt += extra_system_note;
                }
                oss << "<|im_start|>system\n" << sys_txt << "<|im_end|>\n";
            }
        } else {
            oss << "<|im_start|>system\n" << extra_system_note << "<|im_end|>\n";
        }
    }

    for (size_t i = 0; i < conv_msgs.size(); ++i) {
        const auto& m = conv_msgs[i];
        std::string role = json_opt<std::string>(m, "role", "user");
        std::string content = extract_plain_content(m);

        if (role == "tool") {
            std::string prev_role = (i > 0) ? json_opt<std::string>(conv_msgs[i - 1], "role", "user") : "";
            std::string next_role = (i + 1 < conv_msgs.size())
                                        ? json_opt<std::string>(conv_msgs[i + 1], "role", "user")
                                        : "";
            if (i == 0 || prev_role != "tool") {
                oss << "<|im_start|>user";
            }
            oss << "\n<tool_response>\n" << content << "\n</tool_response>";
            if (i + 1 == conv_msgs.size() || next_role != "tool") {
                oss << "<|im_end|>\n";
            }
        } else if (role == "assistant") {
            oss << "<|im_start|>assistant\n" << content;
            if (m.contains("tool_calls") && m["tool_calls"].is_array() && !m["tool_calls"].empty()) {
                for (size_t tc_idx = 0; tc_idx < m["tool_calls"].size(); ++tc_idx) {
                    if ((tc_idx == 0 && !content.empty()) || (tc_idx > 0)) {
                        oss << "\n";
                    }
                    oss << format_tool_call_xml(m["tool_calls"][tc_idx]);
                }
            }
            oss << "<|im_end|>\n";
        } else {
            oss << "<|im_start|>" << role << "\n" << content << "<|im_end|>\n";
        }
    }

    oss << "<|im_start|>assistant\n";
    return oss.str();
}

bool is_declared_tool_name(const json& declared_tools, const std::string& name) {
    if (!declared_tools.is_array() || name.empty()) return false;
    for (const auto& t : declared_tools) {
        if (!t.is_object()) continue;
        if (t.contains("function") && t["function"].is_object() &&
            t["function"].contains("name") && t["function"]["name"].is_string() &&
            t["function"]["name"].get<std::string>() == name) {
            return true;
        }
        if (t.contains("name") && t["name"].is_string() &&
            t["name"].get<std::string>() == name) {
            return true;
        }
    }
    return false;
}

struct JsonBraceState {
    int depth = 0;
    bool in_string = false;
    bool escape = false;
    bool valid_nesting = true;
};

JsonBraceState analyze_json_brace_state(const std::string& s, size_t start = 0) {
    JsonBraceState st;
    for (size_t i = start; i < s.size(); ++i) {
        char c = s[i];
        if (st.in_string) {
            if (st.escape) {
                st.escape = false;
            } else if (c == '\\') {
                st.escape = true;
            } else if (c == '"') {
                st.in_string = false;
            }
            continue;
        }
        if (c == '"') {
            st.in_string = true;
        } else if (c == '{') {
            ++st.depth;
        } else if (c == '}') {
            --st.depth;
            if (st.depth < 0) {
                st.valid_nesting = false;
                break;
            }
        }
    }
    return st;
}

size_t find_balanced_json_object_end(const std::string& s, size_t start) {
    if (start >= s.size() || s[start] != '{') return std::string::npos;
    int depth = 0;
    bool in_string = false;
    bool escape = false;
    for (size_t i = start; i < s.size(); ++i) {
        char c = s[i];
        if (in_string) {
            if (escape) {
                escape = false;
            } else if (c == '\\') {
                escape = true;
            } else if (c == '"') {
                in_string = false;
            }
            continue;
        }
        if (c == '"') {
            in_string = true;
        } else if (c == '{') {
            ++depth;
        } else if (c == '}') {
            --depth;
            if (depth == 0) {
                return i + 1;
            }
        }
    }
    return std::string::npos;
}

// Ritorna: 1 = inizia {"name":..., 0 = non è JSON tool call, -1 = prefisso incompleto
int match_bare_tool_json_start(const std::string& s, size_t pos, bool final_flush) {
    if (pos >= s.size() || s[pos] != '{') return 0;
    size_t i = pos + 1;
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i == s.size()) return final_flush ? 0 : -1;

    const std::string key = "\"name\"";
    size_t avail = s.size() - i;
    if (avail < key.size()) {
        if (!final_flush && key.compare(0, avail, s, i, avail) == 0) return -1;
        return 0;
    }
    if (s.compare(i, key.size(), key) != 0) return 0;
    i += key.size();
    while (i < s.size() && std::isspace(static_cast<unsigned char>(s[i]))) ++i;
    if (i == s.size()) return final_flush ? 0 : -1;
    return (s[i] == ':') ? 1 : 0;
}

bool try_parse_tool_call_json(const std::string& raw, size_t index, ParsedToolCall& out) {
    std::string trimmed = trim_ascii_ws(raw);
    if (trimmed.empty()) return false;

    json j = json::parse(trimmed, nullptr, false);
    if ((j.is_discarded() || !j.is_object()) && trimmed.front() == '{') {
        // Ripara 1-2 '}' finali omesse (es. {"name":..., "arguments":{...} prima di </tool_call> o <tool_call>)
        JsonBraceState bst = analyze_json_brace_state(trimmed);
        if (bst.valid_nesting && !bst.in_string && !bst.escape &&
            bst.depth >= 1 && bst.depth <= 2) {
            std::string repaired = trimmed + std::string(static_cast<size_t>(bst.depth), '}');
            j = json::parse(repaired, nullptr, false);
        }
    }
    if (j.is_discarded() || !j.is_object()) return false;

    const json* obj = &j;
    if ((!j.contains("name") || !j["name"].is_string()) &&
        j.contains("function") && j["function"].is_object()) {
        obj = &j["function"];
    }

    if (!obj->contains("name") || !(*obj)["name"].is_string()) return false;
    std::string name = (*obj)["name"].get<std::string>();
    if (name.empty()) return false;

    std::string args_str = "{}";
    const json* args_ptr = nullptr;
    if (obj->contains("arguments")) {
        args_ptr = &(*obj)["arguments"];
    } else if (obj->contains("parameters")) {
        args_ptr = &(*obj)["parameters"];
    }

    if (args_ptr != nullptr && !args_ptr->is_null()) {
        if (args_ptr->is_string()) {
            std::string s = trim_ascii_ws(args_ptr->get<std::string>());
            if (s.empty()) {
                args_str = "{}";
            } else {
                json parsed_args = json::parse(s, nullptr, false);
                if (!parsed_args.is_discarded()) {
                    args_str = parsed_args.dump(-1, ' ', false, json::error_handler_t::replace);
                } else {
                    args_str = s;
                }
            }
        } else {
            args_str = args_ptr->dump(-1, ' ', false, json::error_handler_t::replace);
        }
    }

    out.id = make_tool_call_id(index);
    out.name = std::move(name);
    out.arguments = std::move(args_str);
    return true;
}

void extract_tool_calls_from_text(const std::string& text,
                                  const json& declared_tools,
                                  bool allow_fallback,
                                  std::vector<ParsedToolCall>& out_calls,
                                  std::string& out_clean_content,
                                  size_t& out_suppressed_post_chars) {
    out_calls.clear();
    out_clean_content.clear();
    out_suppressed_post_chars = 0;

    const std::string open_tag = "<tool_call>";
    const std::string close_tag = "</tool_call>";

    auto append_text_segment = [&](const std::string& seg) {
        if (seg.empty()) return;
        if (out_calls.empty()) {
            out_clean_content += seg;
        } else {
            out_suppressed_post_chars += seg.size();
        }
    };

    size_t pos = 0;
    while (pos < text.size()) {
        size_t open_pos = text.find(open_tag, pos);
        if (open_pos == std::string::npos) {
            append_text_segment(text.substr(pos));
            break;
        }

        append_text_segment(text.substr(pos, open_pos - pos));
        size_t content_start = open_pos + open_tag.size();
        size_t search_from = content_start;
        bool handled = false;

        while (search_from <= text.size()) {
            size_t close_pos = text.find(close_tag, search_from);
            size_t next_open_pos = text.find(open_tag, search_from);

            if (close_pos != std::string::npos &&
                (next_open_pos == std::string::npos || close_pos < next_open_pos)) {
                std::string inner = text.substr(content_start, close_pos - content_start);
                ParsedToolCall tc;
                if (try_parse_tool_call_json(inner, out_calls.size(), tc)) {
                    out_calls.push_back(std::move(tc));
                } else {
                    append_text_segment(text.substr(open_pos, (close_pos + close_tag.size()) - open_pos));
                }
                pos = close_pos + close_tag.size();
                handled = true;
                break;
            }

            if (next_open_pos != std::string::npos) {
                std::string inner = text.substr(content_start, next_open_pos - content_start);
                if (is_all_ascii_ws(inner)) {
                    open_pos = next_open_pos;
                    content_start = next_open_pos + open_tag.size();
                    search_from = content_start;
                    continue;
                }

                ParsedToolCall tc;
                if (try_parse_tool_call_json(inner, out_calls.size(), tc)) {
                    out_calls.push_back(std::move(tc));
                    pos = next_open_pos;
                    handled = true;
                    break;
                }

                std::string trimmed_inner = trim_ascii_ws(inner);
                bool inside_str = false;
                if (!trimmed_inner.empty() && trimmed_inner.front() == '{') {
                    inside_str = analyze_json_brace_state(trimmed_inner).in_string;
                }
                if (!inside_str) {
                    append_text_segment(text.substr(open_pos, next_open_pos - open_pos));
                    open_pos = next_open_pos;
                    content_start = next_open_pos + open_tag.size();
                    search_from = content_start;
                    continue;
                }

                search_from = next_open_pos + open_tag.size();
                continue;
            }

            std::string inner = text.substr(content_start);
            ParsedToolCall tc;
            if (try_parse_tool_call_json(inner, out_calls.size(), tc)) {
                out_calls.push_back(std::move(tc));
            } else {
                append_text_segment(text.substr(open_pos));
            }
            pos = text.size();
            handled = true;
            break;
        }

        if (!handled) {
            append_text_segment(text.substr(open_pos));
            break;
        }
    }

    // Fallback controllato: se non ci sono <tool_call> validi, cerca ```json {...}``` o bare {"name":...}
    // validati rigorosamente contro declared_tools.
    if (out_calls.empty() && allow_fallback && declared_tools.is_array() && !declared_tools.empty()) {
        out_clean_content.clear();
        out_suppressed_post_chars = 0;
        pos = 0;

        while (pos < text.size()) {
            size_t fence_pos = text.find("```", pos);
            size_t bare_pos = std::string::npos;
            for (size_t scan = pos; scan < text.size(); ++scan) {
                if (fence_pos != std::string::npos && scan >= fence_pos) break;
                if (text[scan] == '{' && match_bare_tool_json_start(text, scan, true) == 1) {
                    bare_pos = scan;
                    break;
                }
            }

            if (fence_pos == std::string::npos && bare_pos == std::string::npos) {
                append_text_segment(text.substr(pos));
                break;
            }

            if (fence_pos != std::string::npos && (bare_pos == std::string::npos || fence_pos < bare_pos)) {
                size_t nl_pos = text.find('\n', fence_pos + 3);
                if (nl_pos == std::string::npos) {
                    append_text_segment(text.substr(pos));
                    break;
                }

                std::string lang = trim_ascii_ws(text.substr(fence_pos + 3, nl_pos - (fence_pos + 3)));
                if (lang.empty() || lang == "json" || lang == "JSON") {
                    size_t inner_start = nl_pos + 1;
                    size_t ws = inner_start;
                    while (ws < text.size() && std::isspace(static_cast<unsigned char>(text[ws]))) ++ws;

                    if (ws < text.size() && text[ws] == '{') {
                        size_t json_end = find_balanced_json_object_end(text, ws);
                        if (json_end != std::string::npos) {
                            std::string inner = text.substr(ws, json_end - ws);
                            ParsedToolCall tc;
                            if (try_parse_tool_call_json(inner, out_calls.size(), tc) &&
                                is_declared_tool_name(declared_tools, tc.name)) {
                                append_text_segment(text.substr(pos, fence_pos - pos));
                                out_calls.push_back(std::move(tc));

                                size_t after = json_end;
                                while (after < text.size() && std::isspace(static_cast<unsigned char>(text[after]))) ++after;
                                if (after + 3 <= text.size() && text.compare(after, 3, "```") == 0) {
                                    pos = after + 3;
                                } else {
                                    pos = json_end;
                                }
                                continue;
                            }
                        }
                    }

                    size_t close_fence = text.find("```", nl_pos + 1);
                    if (close_fence != std::string::npos) {
                        std::string inner = text.substr(nl_pos + 1, close_fence - (nl_pos + 1));
                        ParsedToolCall tc;
                        if (try_parse_tool_call_json(inner, out_calls.size(), tc) &&
                            is_declared_tool_name(declared_tools, tc.name)) {
                            append_text_segment(text.substr(pos, fence_pos - pos));
                            out_calls.push_back(std::move(tc));
                            pos = close_fence + 3;
                            continue;
                        }
                        append_text_segment(text.substr(pos, (close_fence + 3) - pos));
                        pos = close_fence + 3;
                        continue;
                    }
                }

                append_text_segment(text.substr(pos, (nl_pos + 1) - pos));
                pos = nl_pos + 1;
                continue;
            }

            // Caso bare_pos
            size_t json_end = find_balanced_json_object_end(text, bare_pos);
            if (json_end != std::string::npos) {
                std::string inner = text.substr(bare_pos, json_end - bare_pos);
                ParsedToolCall tc;
                if (try_parse_tool_call_json(inner, out_calls.size(), tc) &&
                    is_declared_tool_name(declared_tools, tc.name)) {
                    append_text_segment(text.substr(pos, bare_pos - pos));
                    out_calls.push_back(std::move(tc));
                    pos = json_end;
                    continue;
                }
            }
            append_text_segment(text.substr(pos, (bare_pos + 1) - pos));
            pos = bare_pos + 1;
        }
    }

    if (!out_calls.empty()) {
        out_clean_content = trim_ascii_ws(out_clean_content);
    }
}

void strip_stop_sequences(std::string& text, const std::vector<std::string>& stops) {
    size_t earliest = std::string::npos;
    for (const auto& s : stops) {
        if (s.empty()) continue;
        size_t pos = text.find(s);
        if (pos != std::string::npos && pos < earliest) {
            earliest = pos;
        }
    }
    if (earliest != std::string::npos) {
        text.erase(earliest);
    }
}

void apply_sampler(GenieContext& ctx,
                   double temp,
                   double top_p,
                   int32_t top_k,
                   int32_t seed,
                   double presence_pen = 0.15,
                   double freq_pen = 0.0) {
    if (!ctx.sampler) return;

    bool greedy_mode = (temp <= 0.001);
    if (greedy_mode) {
        temp = 0.01;
        top_k = 1;
        top_p = 1.0;
    } else {
        if (temp > 2.0) temp = 2.0;
        if (top_p < 0.01) top_p = 0.01;
        if (top_p > 1.0) top_p = 1.0;
        if (top_k < 0) top_k = 40;
    }

    json sampler_obj = {
        {"version", 1},
        {"seed", seed},
        {"temp", temp},
        {"top-k", top_k},
        {"top-p", top_p}
    };
    if (!greedy_mode) {
        sampler_obj["token-penalty"] = {
            {"version", 1},
            {"penalize-last-n", 64},
            {"repetition-penalty", 1.12},
            {"presence-penalty", presence_pen},
            {"frequency-penalty", freq_pen}
        };
    }

    auto try_apply = [&](const json& cfg) -> bool {
        GenieSamplerConfig_Handle_t sc_handle = nullptr;
        Genie_Status_t st = GenieSamplerConfig_createFromJson(cfg.dump().c_str(), &sc_handle);
        if (st != GENIE_STATUS_SUCCESS || !sc_handle) return false;
        st = GenieSampler_applyConfig(ctx.sampler, sc_handle);
        GenieSamplerConfig_free(sc_handle);
        return st == GENIE_STATUS_SUCCESS;
    };

    if (!try_apply(json{{"sampler", sampler_obj}})) {
        if (sampler_obj.contains("token-penalty")) {
            sampler_obj.erase("token-penalty");
            std::cerr << "[Sampler] Note: token-penalty non accettato, fallback su sampler base." << std::endl;
            if (!try_apply(json{{"sampler", sampler_obj}})) {
                std::cerr << "[Sampler] Warning: GenieSampler_applyConfig fallito anche in fallback." << std::endl;
            }
        }
    }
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

enum class ToolCaptureMode {
    None,
    XmlTag,
    MarkdownFence,
    BareJson
};

size_t detect_verbatim_repetition_tail(const std::string& s) {
    const size_t n = s.size();
    // 1) Blocco >= 180 byte ripetuto 2 volte consecutive in coda (loop multi-paragrafo/tool)
    if (n >= 360) {
        size_t max_len = std::min<size_t>(n / 2, 1200);
        for (size_t len = 180; len <= max_len; ++len) {
            if (s[n - 1] == s[n - 1 - len] &&
                s.compare(n - len, len, s, n - 2 * len, len) == 0 &&
                !is_all_ascii_ws(s.substr(n - len, len))) {
                return len;
            }
        }
    }
    // 2) Frase >= 64 byte ripetuta 3 volte consecutive in coda
    if (n >= 192) {
        size_t max_len = std::min<size_t>(n / 3, 256);
        for (size_t len = 64; len <= max_len; ++len) {
            if (s[n - 1] == s[n - 1 - len] &&
                s.compare(n - len, len, s, n - 2 * len, len) == 0 &&
                s.compare(n - len, len, s, n - 3 * len, len) == 0 &&
                !is_all_ascii_ws(s.substr(n - len, len))) {
                return len * 2;
            }
        }
    }
    return 0;
}

struct QueryStreamState {
    httplib::DataSink* sink = nullptr;
    std::string full_text;
    std::string utf8_carry;
    std::string pending_sse;
    std::vector<std::string> stops;
    std::vector<std::string> sse_keep_patterns;
    std::string finish_reason = "stop";
    std::string chat_id;
    std::string model_id;
    int64_t created_ts = 0;

    bool tools_enabled = false;
    json declared_tools = json::array();
    bool in_tool_call = false;
    ToolCaptureMode capture_mode = ToolCaptureMode::None;
    bool saw_tool_call = false;
    bool hold_ws = true;
    uint32_t tool_call_index = 0;
    std::string tool_buffer;
    std::string fence_open_header;
    std::string inter_tool_ws;
    std::vector<std::string> emitted_tool_names;
    size_t suppressed_post_tool_chars = 0;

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

bool emit_sse_delta_tool_call(QueryStreamState& state, uint32_t index, const ParsedToolCall& tc) {
    if (!state.sink) return true;
    if (!state.sink->is_writable()) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }

    json head_chunk = {
        {"id", state.chat_id},
        {"object", "chat.completion.chunk"},
        {"created", state.created_ts},
        {"model", state.model_id},
        {"choices", json::array({
            {
                {"index", 0},
                {"delta", {
                    {"tool_calls", json::array({
                        {
                            {"index", index},
                            {"id", tc.id},
                            {"type", "function"},
                            {"function", {
                                {"name", tc.name},
                                {"arguments", ""}
                            }}
                        }
                    })}
                }},
                {"finish_reason", nullptr}
            }
        })}
    };
    if (!emit_sse_chunk(*state.sink, head_chunk)) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }

    json args_chunk = {
        {"id", state.chat_id},
        {"object", "chat.completion.chunk"},
        {"created", state.created_ts},
        {"model", state.model_id},
        {"choices", json::array({
            {
                {"index", 0},
                {"delta", {
                    {"tool_calls", json::array({
                        {
                            {"index", index},
                            {"function", {
                                {"arguments", tc.arguments}
                            }}
                        }
                    })}
                }},
                {"finish_reason", nullptr}
            }
        })}
    };
    if (!emit_sse_chunk(*state.sink, args_chunk)) {
        state.abort_requested.store(true, std::memory_order_release);
        return false;
    }
    return true;
}

bool flush_sse_text_segment(QueryStreamState& state, const std::string& seg) {
    if (seg.empty()) return true;
    if (!state.tools_enabled) {
        return emit_sse_delta_text(state, seg);
    }
    // Se almeno un tool call valido è già stato emesso, sopprime eventuale prosa spuria successiva
    // (es. allucinazione del turno successivo) senza interrompere eventuali altri tool call paralleli.
    if (state.saw_tool_call) {
        state.suppressed_post_tool_chars += seg.size();
        return true;
    }
    if (state.hold_ws && is_all_ascii_ws(seg)) {
        state.inter_tool_ws += seg;
        return true;
    }
    std::string combined;
    if (!state.inter_tool_ws.empty()) {
        combined = std::move(state.inter_tool_ws);
        state.inter_tool_ws.clear();
    }
    combined += seg;
    state.hold_ws = false;
    return emit_sse_delta_text(state, combined);
}

bool record_and_emit_tool_call(QueryStreamState& state, const ParsedToolCall& tc) {
    state.inter_tool_ws.clear();
    state.saw_tool_call = true;
    state.hold_ws = true;
    state.finish_reason = "tool_calls";
    state.emitted_tool_names.push_back(tc.name);
    return emit_sse_delta_tool_call(state, state.tool_call_index++, tc);
}

bool process_sse_buffer(QueryStreamState& state, bool final_flush) {
    if (!state.sink) return true;

    if (!state.tools_enabled) {
        if (final_flush) {
            if (!state.pending_sse.empty()) {
                std::string to_send = std::move(state.pending_sse);
                state.pending_sse.clear();
                return emit_sse_delta_text(state, to_send);
            }
            return true;
        }
        size_t keep = matching_stop_prefix_len(state.pending_sse, state.stops);
        if (state.pending_sse.size() > keep) {
            size_t send_len = state.pending_sse.size() - keep;
            std::string to_send = state.pending_sse.substr(0, send_len);
            state.pending_sse.erase(0, send_len);
            return emit_sse_delta_text(state, to_send);
        }
        return true;
    }

    const std::string open_tag = "<tool_call>";
    const std::string close_tag = "</tool_call>";
    constexpr size_t kMaxFallbackBufferBytes = 32768;

    while (!state.pending_sse.empty() || (final_flush && state.in_tool_call)) {
        if (!state.in_tool_call) {
            size_t xml_pos = state.pending_sse.find(open_tag);
            size_t fence_pos = state.pending_sse.find("```");

            size_t bare_pos = std::string::npos;
            size_t incomplete_bare_pos = std::string::npos;
            if (!state.declared_tools.empty()) {
                size_t scan_limit = state.pending_sse.size();
                if (xml_pos != std::string::npos && xml_pos < scan_limit) scan_limit = xml_pos;
                if (fence_pos != std::string::npos && fence_pos < scan_limit) scan_limit = fence_pos;
                for (size_t i = 0; i < scan_limit; ++i) {
                    if (state.pending_sse[i] == '{') {
                        int m = match_bare_tool_json_start(state.pending_sse, i, final_flush);
                        if (m == 1) {
                            bare_pos = i;
                            break;
                        } else if (m == -1) {
                            incomplete_bare_pos = i;
                            break;
                        }
                    }
                }
            }

            size_t earliest = std::string::npos;
            ToolCaptureMode next_mode = ToolCaptureMode::None;
            if (xml_pos != std::string::npos) {
                earliest = xml_pos;
                next_mode = ToolCaptureMode::XmlTag;
            }
            if (fence_pos != std::string::npos && (earliest == std::string::npos || fence_pos < earliest)) {
                earliest = fence_pos;
                next_mode = ToolCaptureMode::MarkdownFence;
            }
            if (bare_pos != std::string::npos && (earliest == std::string::npos || bare_pos < earliest)) {
                earliest = bare_pos;
                next_mode = ToolCaptureMode::BareJson;
            }

            if (next_mode == ToolCaptureMode::XmlTag) {
                if (earliest > 0) {
                    if (!flush_sse_text_segment(state, state.pending_sse.substr(0, earliest))) return false;
                }
                state.pending_sse.erase(0, earliest + open_tag.size());
                state.in_tool_call = true;
                state.capture_mode = ToolCaptureMode::XmlTag;
                state.tool_buffer.clear();
                state.fence_open_header.clear();
                continue;
            }

            if (next_mode == ToolCaptureMode::MarkdownFence) {
                size_t nl_pos = state.pending_sse.find('\n', earliest + 3);
                if (nl_pos == std::string::npos) {
                    if (earliest > 0) {
                        if (!flush_sse_text_segment(state, state.pending_sse.substr(0, earliest))) return false;
                        state.pending_sse.erase(0, earliest);
                    }
                    if (final_flush) {
                        std::string rest = std::move(state.pending_sse);
                        state.pending_sse.clear();
                        if (!flush_sse_text_segment(state, rest)) return false;
                    }
                    break;
                }

                std::string lang = trim_ascii_ws(
                    state.pending_sse.substr(earliest + 3, nl_pos - (earliest + 3)));
                if (!state.declared_tools.empty() &&
                    (lang.empty() || lang == "json" || lang == "JSON")) {
                    if (earliest > 0) {
                        if (!flush_sse_text_segment(state, state.pending_sse.substr(0, earliest))) return false;
                    }
                    state.fence_open_header = state.pending_sse.substr(earliest, (nl_pos + 1) - earliest);
                    state.pending_sse.erase(0, nl_pos + 1);
                    state.in_tool_call = true;
                    state.capture_mode = ToolCaptureMode::MarkdownFence;
                    state.tool_buffer.clear();
                    continue;
                }

                // Altri linguaggi (es. ```python, ```cpp): flush immediato senza attesa
                std::string seg = state.pending_sse.substr(0, nl_pos + 1);
                state.pending_sse.erase(0, nl_pos + 1);
                if (!flush_sse_text_segment(state, seg)) return false;
                continue;
            }

            if (next_mode == ToolCaptureMode::BareJson) {
                if (earliest > 0) {
                    if (!flush_sse_text_segment(state, state.pending_sse.substr(0, earliest))) return false;
                }
                state.pending_sse.erase(0, earliest);
                state.in_tool_call = true;
                state.capture_mode = ToolCaptureMode::BareJson;
                state.tool_buffer.clear();
                state.fence_open_header.clear();
                continue;
            }

            if (final_flush) {
                std::string rest = std::move(state.pending_sse);
                state.pending_sse.clear();
                if (!rest.empty()) {
                    if (!flush_sse_text_segment(state, rest)) return false;
                }
                break;
            }

            size_t keep = matching_stop_prefix_len(state.pending_sse, state.sse_keep_patterns);
            if (incomplete_bare_pos != std::string::npos) {
                size_t bare_keep = state.pending_sse.size() - incomplete_bare_pos;
                if (bare_keep > keep) keep = bare_keep;
            }
            if (state.pending_sse.size() > keep) {
                size_t send_len = state.pending_sse.size() - keep;
                std::string to_send = state.pending_sse.substr(0, send_len);
                state.pending_sse.erase(0, send_len);
                if (!flush_sse_text_segment(state, to_send)) return false;
            }
            break;
        } else {
            if (!final_flush) {
                size_t stop_keep = matching_stop_prefix_len(state.pending_sse, state.stops);
                if (state.pending_sse.size() > stop_keep) {
                    size_t move_len = state.pending_sse.size() - stop_keep;
                    state.tool_buffer.append(state.pending_sse, 0, move_len);
                    state.pending_sse.erase(0, move_len);
                }
            } else if (!state.pending_sse.empty()) {
                state.tool_buffer.append(state.pending_sse);
                state.pending_sse.clear();
            }

            if (state.capture_mode == ToolCaptureMode::XmlTag) {
                size_t search_from = 0;
                bool progressed = false;

                while (search_from <= state.tool_buffer.size()) {
                    size_t close_pos = state.tool_buffer.find(close_tag, search_from);
                    size_t next_open_pos = state.tool_buffer.find(open_tag, search_from);

                    if (close_pos != std::string::npos &&
                        (next_open_pos == std::string::npos || close_pos < next_open_pos)) {
                        std::string inner = state.tool_buffer.substr(0, close_pos);
                        std::string tail = state.tool_buffer.substr(close_pos + close_tag.size());
                        state.tool_buffer.clear();
                        state.in_tool_call = false;
                        state.capture_mode = ToolCaptureMode::None;

                        if (!tail.empty()) {
                            state.pending_sse.insert(0, tail);
                        }

                        ParsedToolCall tc;
                        if (try_parse_tool_call_json(inner, state.tool_call_index, tc)) {
                            if (!record_and_emit_tool_call(state, tc)) return false;
                        } else {
                            std::string fallback = open_tag + inner + close_tag;
                            if (!flush_sse_text_segment(state, fallback)) return false;
                        }
                        progressed = true;
                        break;
                    }

                    if (next_open_pos != std::string::npos) {
                        std::string inner = state.tool_buffer.substr(0, next_open_pos);
                        if (is_all_ascii_ws(inner)) {
                            // Tag <tool_call> duplicato consecutivo (es. <tool_call>\n<tool_call>)
                            state.tool_buffer.erase(0, next_open_pos + open_tag.size());
                            search_from = 0;
                            continue;
                        }

                        ParsedToolCall tc;
                        if (try_parse_tool_call_json(inner, state.tool_call_index, tc)) {
                            std::string rest = state.tool_buffer.substr(next_open_pos);
                            state.tool_buffer.clear();
                            state.in_tool_call = false;
                            state.capture_mode = ToolCaptureMode::None;
                            state.pending_sse.insert(0, rest);

                            if (!record_and_emit_tool_call(state, tc)) return false;
                            progressed = true;
                            break;
                        }

                        std::string trimmed_inner = trim_ascii_ws(inner);
                        bool inside_str = false;
                        if (!trimmed_inner.empty() && trimmed_inner.front() == '{') {
                            inside_str = analyze_json_brace_state(trimmed_inner).in_string;
                        }
                        if (!inside_str) {
                            // Blocco precedente malformato seguito da nuovo <tool_call> fuori da stringhe JSON
                            if (!flush_sse_text_segment(state, open_tag + inner)) return false;
                            state.tool_buffer.erase(0, next_open_pos + open_tag.size());
                            search_from = 0;
                            continue;
                        }

                        search_from = next_open_pos + open_tag.size();
                        continue;
                    }

                    break;
                }

                if (progressed) continue;

                if (final_flush) {
                    ParsedToolCall tc;
                    if (try_parse_tool_call_json(state.tool_buffer, state.tool_call_index, tc)) {
                        state.tool_buffer.clear();
                        state.in_tool_call = false;
                        state.capture_mode = ToolCaptureMode::None;
                        if (!record_and_emit_tool_call(state, tc)) return false;
                    } else {
                        std::string fallback = open_tag + state.tool_buffer;
                        state.tool_buffer.clear();
                        state.in_tool_call = false;
                        state.capture_mode = ToolCaptureMode::None;
                        if (!flush_sse_text_segment(state, fallback)) return false;
                    }
                    break;
                }
                break;
            } else if (state.capture_mode == ToolCaptureMode::MarkdownFence) {
                size_t ws = 0;
                while (ws < state.tool_buffer.size() &&
                       std::isspace(static_cast<unsigned char>(state.tool_buffer[ws]))) {
                    ++ws;
                }

                if (ws < state.tool_buffer.size() && state.tool_buffer[ws] == '{') {
                    size_t json_end = find_balanced_json_object_end(state.tool_buffer, ws);
                    if (json_end != std::string::npos) {
                        size_t after = json_end;
                        while (after < state.tool_buffer.size() &&
                               std::isspace(static_cast<unsigned char>(state.tool_buffer[after]))) {
                            ++after;
                        }
                        // Attende brevemente la chiusura ``` se subito dopo } ci sono solo spazi/a-capo
                        if (!final_flush && after == state.tool_buffer.size() &&
                            (state.tool_buffer.size() - json_end) < 8) {
                            break;
                        }

                        std::string inner = state.tool_buffer.substr(ws, json_end - ws);
                        std::string tail;
                        std::string consumed_raw;
                        if (after + 3 <= state.tool_buffer.size() &&
                            state.tool_buffer.compare(after, 3, "```") == 0) {
                            consumed_raw = state.tool_buffer.substr(0, after + 3);
                            tail = state.tool_buffer.substr(after + 3);
                        } else if (!final_flush && after < state.tool_buffer.size() &&
                                   state.tool_buffer.compare(after, std::min<size_t>(2, state.tool_buffer.size() - after), "``") == 0 &&
                                   (state.tool_buffer.size() - after) < 3) {
                            break;
                        } else {
                            consumed_raw = state.tool_buffer.substr(0, json_end);
                            tail = state.tool_buffer.substr(json_end);
                        }

                        std::string header = std::move(state.fence_open_header);
                        state.fence_open_header.clear();
                        state.tool_buffer.clear();
                        state.in_tool_call = false;
                        state.capture_mode = ToolCaptureMode::None;
                        if (!tail.empty()) {
                            state.pending_sse.insert(0, tail);
                        }

                        ParsedToolCall tc;
                        if (try_parse_tool_call_json(inner, state.tool_call_index, tc) &&
                            is_declared_tool_name(state.declared_tools, tc.name)) {
                            if (!record_and_emit_tool_call(state, tc)) return false;
                        } else {
                            if (!flush_sse_text_segment(state, header + consumed_raw)) return false;
                        }
                        continue;
                    }
                }

                size_t close_fence = state.tool_buffer.find("```");
                if (close_fence != std::string::npos) {
                    std::string inner = state.tool_buffer.substr(0, close_fence);
                    std::string tail = state.tool_buffer.substr(close_fence + 3);
                    std::string header = std::move(state.fence_open_header);
                    state.fence_open_header.clear();
                    state.tool_buffer.clear();
                    state.in_tool_call = false;
                    state.capture_mode = ToolCaptureMode::None;
                    if (!tail.empty()) {
                        state.pending_sse.insert(0, tail);
                    }

                    ParsedToolCall tc;
                    if (try_parse_tool_call_json(inner, state.tool_call_index, tc) &&
                        is_declared_tool_name(state.declared_tools, tc.name)) {
                        if (!record_and_emit_tool_call(state, tc)) return false;
                    } else {
                        if (!flush_sse_text_segment(state, header + inner + "```")) return false;
                    }
                    continue;
                }

                if (final_flush || state.tool_buffer.size() > kMaxFallbackBufferBytes) {
                    std::string fallback = state.fence_open_header + state.tool_buffer;
                    state.fence_open_header.clear();
                    state.tool_buffer.clear();
                    state.in_tool_call = false;
                    state.capture_mode = ToolCaptureMode::None;
                    if (!flush_sse_text_segment(state, fallback)) return false;
                    if (final_flush) break;
                    continue;
                }
                break;
            } else if (state.capture_mode == ToolCaptureMode::BareJson) {
                size_t json_end = find_balanced_json_object_end(state.tool_buffer, 0);
                if (json_end != std::string::npos) {
                    std::string inner = state.tool_buffer.substr(0, json_end);
                    std::string tail = state.tool_buffer.substr(json_end);
                    state.tool_buffer.clear();
                    state.in_tool_call = false;
                    state.capture_mode = ToolCaptureMode::None;
                    if (!tail.empty()) {
                        state.pending_sse.insert(0, tail);
                    }

                    ParsedToolCall tc;
                    if (try_parse_tool_call_json(inner, state.tool_call_index, tc) &&
                        is_declared_tool_name(state.declared_tools, tc.name)) {
                        if (!record_and_emit_tool_call(state, tc)) return false;
                    } else {
                        if (!flush_sse_text_segment(state, inner)) return false;
                    }
                    continue;
                }

                if (final_flush || state.tool_buffer.size() > kMaxFallbackBufferBytes) {
                    std::string fallback = std::move(state.tool_buffer);
                    state.tool_buffer.clear();
                    state.in_tool_call = false;
                    state.capture_mode = ToolCaptureMode::None;
                    if (!flush_sse_text_segment(state, fallback)) return false;
                    if (final_flush) break;
                    continue;
                }
                break;
            }
        }
    }

    if (final_flush && !state.inter_tool_ws.empty() && !state.saw_tool_call) {
        std::string ws = std::move(state.inter_tool_ws);
        state.inter_tool_ws.clear();
        if (!emit_sse_delta_text(state, ws)) return false;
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

            state->full_text += combined;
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
                state->pending_sse.erase(earliest_stop);
                state->utf8_carry.clear();
                state->stop_hit = true;
                process_sse_buffer(*state, true);
                return;
            }

            size_t dup_trim = detect_verbatim_repetition_tail(state->full_text);
            if (dup_trim > 0) {
                std::cerr << "[AntiLoop/SSE] Loop ripetitivo rilevato (" << dup_trim
                          << "B), interrompo generazione..." << std::endl;
                size_t drop_sse = std::min(dup_trim, state->pending_sse.size());
                state->pending_sse.erase(state->pending_sse.size() - drop_sse);
                state->utf8_carry.clear();
                state->stop_hit = true;
                state->abort_requested.store(true, std::memory_order_release);
                process_sse_buffer(*state, true);
                return;
            }

            if (!process_sse_buffer(*state, false)) {
                return;
            }
        } else {
            state->full_text += chunk;

            size_t dup_trim = detect_verbatim_repetition_tail(state->full_text);
            if (dup_trim > 0) {
                std::cerr << "[AntiLoop/Sync] Loop ripetitivo rilevato (" << dup_trim
                          << "B), interrompo generazione..." << std::endl;
                state->full_text.erase(state->full_text.size() - dup_trim);
                state->stop_hit = true;
                state->abort_requested.store(true, std::memory_order_release);
                return;
            }
        }
    }

    if (sentenceCode == GENIE_DIALOG_SENTENCE_END && state->sink != nullptr && !state->stop_hit) {
        if (!state->utf8_carry.empty()) {
            state->pending_sse += state->utf8_carry;
            state->full_text += state->utf8_carry;
            state->utf8_carry.clear();
        }
        strip_stop_sequences(state->pending_sse, state->stops);
        process_sse_buffer(*state, true);
        state->stop_hit = true;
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
              << " (context=" << ctx.context_size
              << ", NPU_DEBUG=" << (is_npu_debug_enabled() ? "1" : "0") << ")..." << std::endl;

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
        const bool npu_debug = is_npu_debug_enabled();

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

        bool has_explicit_temp = req_json.contains("temperature") && !req_json["temperature"].is_null();
        bool has_explicit_top_p = req_json.contains("top_p") && !req_json["top_p"].is_null();
        bool has_explicit_top_k = req_json.contains("top_k") && !req_json["top_k"].is_null();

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

        // Cache budget reale ar128 su cl4096: 4096 - 128 = 3968; safe_limit = 4096 - 160 = 3936
        const uint32_t safe_limit = (ctx.context_size > 160) ? (ctx.context_size - 160) : ctx.context_size;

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
            : (safe_limit > 64 ? safe_limit - 64 : safe_limit);

        bool has_tools = req_json.contains("tools") && req_json["tools"].is_array() &&
                         !req_json["tools"].empty();

        ToolChoiceMode choice_mode = ToolChoiceMode::Auto;
        std::string choice_label = "auto";
        std::string forced_tool_name;
        if (req_json.contains("tool_choice") && !req_json["tool_choice"].is_null()) {
            const auto& tc = req_json["tool_choice"];
            if (tc.is_string()) {
                std::string s = tc.get<std::string>();
                if (s == "none") {
                    choice_mode = ToolChoiceMode::None;
                    choice_label = "none";
                } else if (s == "required") {
                    choice_mode = ToolChoiceMode::Required;
                    choice_label = "required";
                } else if (s == "auto") {
                    choice_mode = ToolChoiceMode::Auto;
                    choice_label = "auto";
                } else {
                    res.status = 400;
                    res.set_content(
                        make_openai_error("Valore 'tool_choice' non supportato: " + s,
                                          "invalid_request_error", "invalid_tool_choice")
                            .dump(),
                        "application/json");
                    return;
                }
            } else if (tc.is_object()) {
                std::string tc_type = json_opt<std::string>(tc, "type", "function");
                if (tc_type == "function" && tc.contains("function") && tc["function"].is_object()) {
                    forced_tool_name = json_opt<std::string>(tc["function"], "name", "");
                } else if (tc.contains("name") && tc["name"].is_string()) {
                    forced_tool_name = tc["name"].get<std::string>();
                }
                if (forced_tool_name.empty()) {
                    res.status = 400;
                    res.set_content(
                        make_openai_error("Oggetto 'tool_choice' privo di function.name valido.",
                                          "invalid_request_error", "invalid_tool_choice")
                            .dump(),
                        "application/json");
                    return;
                }
                choice_mode = ToolChoiceMode::Named;
                choice_label = "named:" + forced_tool_name;
            }
        }

        if ((choice_mode == ToolChoiceMode::Required || choice_mode == ToolChoiceMode::Named) && !has_tools) {
            res.status = 400;
            res.set_content(
                make_openai_error("tool_choice richiede un array 'tools' non vuoto.",
                                  "invalid_request_error", "invalid_tool_choice")
                    .dump(),
                "application/json");
            return;
        }

        json effective_tools = json::array();
        if (has_tools && choice_mode != ToolChoiceMode::None) {
            if (choice_mode == ToolChoiceMode::Named) {
                for (const auto& t : req_json["tools"]) {
                    std::string t_name;
                    if (t.is_object() && t.contains("function") && t["function"].is_object()) {
                        t_name = json_opt<std::string>(t["function"], "name", "");
                    } else if (t.is_object()) {
                        t_name = json_opt<std::string>(t, "name", "");
                    }
                    if (t_name == forced_tool_name) {
                        effective_tools.push_back(t);
                    }
                }
                if (effective_tools.empty()) {
                    res.status = 400;
                    res.set_content(
                        make_openai_error("Funzione '" + forced_tool_name + "' non trovata in 'tools'.",
                                          "invalid_request_error", "invalid_tool_choice")
                            .dump(),
                        "application/json");
                    return;
                }
            } else {
                effective_tools = req_json["tools"];
            }
        }

        std::string tools_block = build_qwen3_tools_block(effective_tools, choice_mode, forced_tool_name);
        std::string extra_system_note;
        if (choice_mode == ToolChoiceMode::None && has_tools) {
            extra_system_note = "Do not call any functions or tools. Respond directly to the user.";
        }
        bool tools_enabled = !tools_block.empty();

        // Con tool calling attivo, evita sampling troppo permissivo se il client non ha fissato parametri
        if (tools_enabled) {
            if (!has_explicit_temp) temp = 0.45;
            if (!has_explicit_top_p) top_p = 0.85;
            if (!has_explicit_top_k) top_k = 20;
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

        auto slice_conv = [&](size_t drop_conv_count) {
            std::vector<json> out;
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
        bool tools_dropped_for_overflow = false;

        {
            std::lock_guard<std::mutex> lock(ctx.npu_mutex);

            prompt = build_chatml_prompt_from_messages(
                system_msgs, conv_msgs, tools_block, extra_system_note);
            prompt_tokens = measure_prompt(prompt);

            // Sliding-window applicativo: prima taglia i vecchi turni di conversazione mantenendo i tools
            if (prompt_tokens > max_prompt_budget && conv_msgs.size() > 1) {
                size_t max_drop = conv_msgs.size() - 1;
                for (size_t drop = 1; drop <= max_drop; ++drop) {
                    // Evita, se possibile, di iniziare la finestra tagliata con un messaggio role="tool" orfano
                    std::string head_role = json_opt<std::string>(conv_msgs[drop], "role", "user");
                    if (head_role == "tool" && drop < max_drop) {
                        continue;
                    }
                    std::string candidate = build_chatml_prompt_from_messages(
                        system_msgs, slice_conv(drop), tools_block, extra_system_note);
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
                          << " / " << max_prompt_budget << " tok, tools="
                          << (tools_enabled ? "on" : "off") << ")." << std::endl;
            }

            // Solo come ultima risorsa, se nemmeno l'ultimo turno + tools entra nel safe_limit, esclude tools (se auto)
            if (tools_enabled && choice_mode == ToolChoiceMode::Auto && prompt_tokens >= safe_limit - 16) {
                std::string no_tools_prompt = build_chatml_prompt_from_messages(
                    system_msgs, slice_conv(dropped_turns), "", extra_system_note);
                uint32_t no_tools_tok = measure_prompt(no_tools_prompt);
                std::cout << "[Chat] Prompt con tools oltre safe_limit (" << prompt_tokens
                          << " tok >= " << (safe_limit - 16)
                          << "); escludo tools -> " << no_tools_tok << " tok." << std::endl;
                tools_block.clear();
                tools_enabled = false;
                effective_tools = json::array();
                tools_dropped_for_overflow = true;
                prompt = std::move(no_tools_prompt);
                prompt_tokens = no_tools_tok;
            }
        }

        if (prompt_tokens >= safe_limit - 16) {
            std::cerr << "[400] context_length_exceeded: prompt_tokens=" << prompt_tokens
                      << " >= " << (safe_limit - 16) << std::endl;
            res.status = 400;
            res.set_content(
                make_openai_error(
                    "Singolo messaggio/system/tools prompt troppo lungo (" + std::to_string(prompt_tokens) +
                        " token su safe_limit " + std::to_string(safe_limit) + ").",
                    "invalid_request_error",
                    "context_length_exceeded")
                    .dump(),
                "application/json");
            return;
        }

        uint32_t remaining_ctx = safe_limit - prompt_tokens;
        uint32_t effective_max_tokens = std::max<uint32_t>(1, std::min(requested_max, remaining_ctx));

        std::string chat_id = make_chat_id();
        int64_t created_ts = unix_timestamp_now();

        if (npu_debug) {
            std::lock_guard<std::mutex> lk(g_log_mutex);
            std::fprintf(
                stderr,
                "[DEBUG/REQ] id=%s stream=%s body=%zuB msgs=%zu(sys=%zu,conv=%zu,dropped=%zu) "
                "tools=%zu(choice=%s,overflow_drop=%d) sampler=(temp=%.2f,top_p=%.2f,top_k=%d,seed=%d) "
                "tokens=(prompt=%u/budget=%u/safe=%u,req_max=%u,eff_max=%u) prompt_preview=\"%s\"\n",
                chat_id.c_str(),
                stream ? "true" : "false",
                req.body.size(),
                req_json["messages"].size(),
                system_msgs.size(),
                conv_msgs.size(),
                dropped_turns,
                tools_enabled ? effective_tools.size() : size_t(0),
                choice_label.c_str(),
                tools_dropped_for_overflow ? 1 : 0,
                temp,
                top_p,
                top_k,
                seed,
                prompt_tokens,
                max_prompt_budget,
                safe_limit,
                requested_max,
                effective_max_tokens,
                compact_preview_for_log(prompt, 500).c_str());
            if (remaining_ctx < 256) {
                std::fprintf(stderr,
                             "[DEBUG/WARN] remaining_ctx=%u molto stretto: possibile troncamento JSON in risposta.\n",
                             remaining_ctx);
            }
            std::fflush(stderr);
        }

        std::cout << "[Chat] stream=" << (stream ? "true" : "false")
                  << " prompt_tokens=" << prompt_tokens
                  << " max_gen=" << effective_max_tokens
                  << " dropped=" << dropped_turns
                  << " tools=" << (tools_enabled ? std::to_string(effective_tools.size()) : "0")
                  << " body_bytes=" << req.body.size() << std::endl;

        if (stream) {
            res.set_header("Cache-Control", "no-cache");
            res.set_header("Connection", "keep-alive");

            res.set_chunked_content_provider(
                "text/event-stream",
                [&ctx, prompt, stops, temp, top_p, top_k, seed, prompt_tokens, effective_max_tokens,
                 chat_id, created_ts, include_usage, tools_enabled, effective_tools, npu_debug](
                    size_t /*offset*/, httplib::DataSink& sink) {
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
                    state.sse_keep_patterns = stops;
                    if (tools_enabled) {
                        state.sse_keep_patterns.emplace_back("<tool_call>");
                        state.sse_keep_patterns.emplace_back("```");
                    }
                    state.tools_enabled = tools_enabled;
                    state.declared_tools = effective_tools;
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
                            state.full_text += state.utf8_carry;
                            state.utf8_carry.clear();
                        }
                        strip_stop_sequences(state.pending_sse, state.stops);
                        process_sse_buffer(state, true);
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
                    if (!state.saw_tool_call &&
                        completion_tokens >= effective_max_tokens &&
                        !state.stop_hit) {
                        state.finish_reason = "length";
                    }

                    ensure_dialog_reset(ctx, "post-sse");

                    if (npu_debug) {
                        std::string names;
                        for (size_t i = 0; i < state.emitted_tool_names.size(); ++i) {
                            if (i > 0) names += ",";
                            names += state.emitted_tool_names[i];
                        }
                        std::lock_guard<std::mutex> lk(g_log_mutex);
                        std::fprintf(
                            stderr,
                            "[DEBUG/RES] id=%s mode=sse q_st=%d occ_post=%u completion_tok=%u "
                            "tool_calls=%u[%s] suppressed_post=%zu finish_reason=%s raw=\"%s\"\n",
                            chat_id.c_str(),
                            static_cast<int>(q_st),
                            occ_post_query,
                            completion_tokens,
                            state.tool_call_index,
                            names.c_str(),
                            state.suppressed_post_tool_chars,
                            state.finish_reason.c_str(),
                            compact_preview_for_log(state.full_text, 900).c_str());
                        std::fflush(stderr);
                    }

                    std::cout << "[KV/SSE] occ_post_query=" << occ_post_query
                              << " completion_tok=" << completion_tokens
                              << " tool_calls=" << state.tool_call_index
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
        state.tools_enabled = tools_enabled;
        state.declared_tools = effective_tools;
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

        json message_obj = {{"role", "assistant"}};
        std::vector<ParsedToolCall> parsed_calls;
        std::string clean_content = state.full_text;
        size_t suppressed_post_chars = 0;

        if (tools_enabled) {
            extract_tool_calls_from_text(
                state.full_text,
                effective_tools,
                true,
                parsed_calls,
                clean_content,
                suppressed_post_chars);
        }

        if (!parsed_calls.empty()) {
            if (clean_content.empty()) {
                message_obj["content"] = nullptr;
            } else {
                message_obj["content"] = clean_content;
            }
            json tc_array = json::array();
            for (const auto& tc : parsed_calls) {
                tc_array.push_back({
                    {"id", tc.id},
                    {"type", "function"},
                    {"function", {
                        {"name", tc.name},
                        {"arguments", tc.arguments}
                    }}
                });
            }
            message_obj["tool_calls"] = std::move(tc_array);
            state.finish_reason = "tool_calls";
        } else {
            message_obj["content"] = clean_content;
            if (completion_tokens >= effective_max_tokens && !state.stop_hit) {
                state.finish_reason = "length";
            }
        }

        if (npu_debug) {
            std::string names;
            for (size_t i = 0; i < parsed_calls.size(); ++i) {
                if (i > 0) names += ",";
                names += parsed_calls[i].name;
            }
            std::lock_guard<std::mutex> lk(g_log_mutex);
            std::fprintf(
                stderr,
                "[DEBUG/RES] id=%s mode=sync q_st=%d occ_post=%u completion_tok=%u "
                "tool_calls=%zu[%s] suppressed_post=%zu finish_reason=%s raw=\"%s\"\n",
                chat_id.c_str(),
                static_cast<int>(q_st),
                occ_post_query,
                completion_tokens,
                parsed_calls.size(),
                names.c_str(),
                suppressed_post_chars,
                state.finish_reason.c_str(),
                compact_preview_for_log(state.full_text, 900).c_str());
            std::fflush(stderr);
        }

        json response_json = {
            {"id", chat_id},
            {"object", "chat.completion"},
            {"created", created_ts},
            {"model", ctx.model_id},
            {"choices", json::array({
                {
                    {"index", 0},
                    {"message", std::move(message_obj)},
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