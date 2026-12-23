#include <nx/yaz0_guard.h>
#include <nx/pc_button_prompts.h>
#include <nx/runtime.h>
#include "platform.h"
#include "slow_load_scope.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <sstream>
#include <stdexcept>
#include <string>
#include <vector>

#ifdef _WIN32
#define NOMINMAX
#include <windows.h>
#endif

namespace nx {

const char* yaz0_status_name(Yaz0Status status) {
    switch (status) {
        case Yaz0Status::Ok: return "ok";
        case Yaz0Status::NullPointer: return "null_pointer";
        case Yaz0Status::TruncatedHeader: return "truncated_header";
        case Yaz0Status::BadMagic: return "bad_magic";
        case Yaz0Status::OutputExceedsCapacity: return "output_exceeds_capacity";
        case Yaz0Status::SourceTooLarge: return "source_too_large";
        case Yaz0Status::UnreadableSource: return "unreadable_source";
        case Yaz0Status::TruncatedInput: return "truncated_input";
        case Yaz0Status::InvalidBackreferenceDistance: return "invalid_backreference_distance";
        case Yaz0Status::RunLengthOverflow: return "run_length_overflow";
        case Yaz0Status::ConcurrentMutation: return "concurrent_mutation";
        case Yaz0Status::DecoderMismatch: return "decoder_mismatch";
    }
    return "unknown";
}

namespace {

constexpr uint32_t kMaxCopyBytes = 64u * 1024u * 1024u;
constexpr uint32_t kMaxCaptureBytes = 16u * 1024u * 1024u;
constexpr uint32_t kMaxCaptures = 4u;

uint32_t read_be32(const uint8_t* p) {
    return (uint32_t(p[0]) << 24) | (uint32_t(p[1]) << 16) | (uint32_t(p[2]) << 8) | uint32_t(p[3]);
}

std::string sha256_hex(const uint8_t* data, size_t len) {
    static constexpr uint32_t k[64] = {
        0x428a2f98u, 0x71374491u, 0xb5c0fbcfu, 0xe9b5dba5u, 0x3956c25bu, 0x59f111f1u, 0x923f82a4u, 0xab1c5ed5u,
        0xd807aa98u, 0x12835b01u, 0x243185beu, 0x550c7dc3u, 0x72be5d74u, 0x80deb1feu, 0x9bdc06a7u, 0xc19bf174u,
        0xe49b69c1u, 0xefbe4786u, 0x0fc19dc6u, 0x240ca1ccu, 0x2de92c6fu, 0x4a7484aau, 0x5cb0a9dcu, 0x76f988dau,
        0x983e5152u, 0xa831c66du, 0xb00327c8u, 0xbf597fc7u, 0xc6e00bf3u, 0xd5a79147u, 0x06ca6351u, 0x14292967u,
        0x27b70a85u, 0x2e1b2138u, 0x4d2c6dfcu, 0x53380d13u, 0x650a7354u, 0x766a0abbu, 0x81c2c92eu, 0x92722c85u,
        0xa2bfe8a1u, 0xa81a664bu, 0xc24b8b70u, 0xc76c51a3u, 0xd192e819u, 0xd6990624u, 0xf40e3585u, 0x106aa070u,
        0x19a4c116u, 0x1e376c08u, 0x2748774cu, 0x34b0bcb5u, 0x391c0cb3u, 0x4ed8aa4au, 0x5b9cca4fu, 0x682e6ff3u,
        0x748f82eeu, 0x78a5636fu, 0x84c87814u, 0x8cc70208u, 0x90befffau, 0xa4506cebu, 0xbef9a3f7u, 0xc67178f2u,
    };
    auto rotr = [](uint32_t x, uint32_t n) { return (x >> n) | (x << (32u - n)); };
    uint32_t h[8] = {0x6a09e667u, 0xbb67ae85u, 0x3c6ef372u, 0xa54ff53au,
                     0x510e527fu, 0x9b05688cu, 0x1f83d9abu, 0x5be0cd19u};

    const uint64_t total_bits = uint64_t(len) * 8ull;
    const size_t padded_len = ((len + 9 + 63) / 64) * 64;
    auto block_byte = [&](size_t idx) -> uint8_t {
        if (idx < len) return data[idx];
        if (idx == len) return 0x80u;
        if (idx >= padded_len - 8) return uint8_t((total_bits >> ((padded_len - 1 - idx) * 8)) & 0xFFu);
        return 0;
    };

    for (size_t off = 0; off < padded_len; off += 64) {
        uint32_t w[64];
        for (size_t i = 0; i < 16; ++i) {
            const size_t b = off + i * 4;
            w[i] = (uint32_t(block_byte(b)) << 24) | (uint32_t(block_byte(b + 1)) << 16) |
                   (uint32_t(block_byte(b + 2)) << 8) | uint32_t(block_byte(b + 3));
        }
        for (size_t i = 16; i < 64; ++i) {
            uint32_t s0 = rotr(w[i - 15], 7) ^ rotr(w[i - 15], 18) ^ (w[i - 15] >> 3);
            uint32_t s1 = rotr(w[i - 2], 17) ^ rotr(w[i - 2], 19) ^ (w[i - 2] >> 10);
            w[i] = w[i - 16] + s0 + w[i - 7] + s1;
        }
        uint32_t a = h[0], b = h[1], c = h[2], d = h[3], e = h[4], f = h[5], g = h[6], hh = h[7];
        for (size_t i = 0; i < 64; ++i) {
            uint32_t S1 = rotr(e, 6) ^ rotr(e, 11) ^ rotr(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t temp1 = hh + S1 + ch + k[i] + w[i];
            uint32_t S0 = rotr(a, 2) ^ rotr(a, 13) ^ rotr(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t temp2 = S0 + maj;
            hh = g; g = f; f = e; e = d + temp1;
            d = c; c = b; b = a; a = temp1 + temp2;
        }
        h[0] += a; h[1] += b; h[2] += c; h[3] += d;
        h[4] += e; h[5] += f; h[6] += g; h[7] += hh;
    }

    char hex[65];
    for (int i = 0; i < 8; ++i) std::snprintf(hex + i * 8, 9, "%08x", h[i]);
    hex[64] = '\0';
    return std::string(hex);
}

std::string hex_bytes(const uint8_t* data, size_t len) {
    static const char kHex[] = "0123456789abcdef";
    std::string out;
    out.reserve(len * 2);
    for (size_t i = 0; i < len; ++i) {
        out.push_back(kHex[(data[i] >> 4) & 0xFu]);
        out.push_back(kHex[data[i] & 0xFu]);
    }
    return out;
}

std::string json_escape(const char* s) {
    std::string out;
    if (!s) return out;
    for (const unsigned char* p = reinterpret_cast<const unsigned char*>(s); *p; ++p) {
        switch (*p) {
            case '"': out += "\\\""; break;
            case '\\': out += "\\\\"; break;
            case '\n': out += "\\n"; break;
            case '\r': out += "\\r"; break;
            case '\t': out += "\\t"; break;
            default:
                if (*p < 0x20) {
                    char buf[8];
                    std::snprintf(buf, sizeof buf, "\\u%04x", *p);
                    out += buf;
                } else {
                    out.push_back(char(*p));
                }
        }
    }
    return out;
}

bool safe_read_bytes(uint64_t address, void* out, size_t length) {
    if (!length) return true;
    if (!address || address > UINT64_MAX - length) return false;
#ifdef _WIN32
    SIZE_T total = 0;
    uint8_t* dst = static_cast<uint8_t*>(out);
    while (total < length) {
        SIZE_T chunk = 0;
        const SIZE_T want = std::min<SIZE_T>(length - total, 1024u * 1024u);
        if (!ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<const void*>(address + total),
                               dst + total, want, &chunk) || chunk != want) {
            return false;
        }
        total += chunk;
    }
    return true;
#else
    std::memcpy(out, reinterpret_cast<const void*>(address), length);
    return true;
#endif
}

struct AssetHint {
    uint64_t src = 0;
    uint32_t src_size = 0;
    char path[256]{};
};
thread_local AssetHint t_asset_hint{};

struct Yaz0TraceEntry {
    uint64_t seq = 0;
    uint64_t src = 0;
    uint32_t src_size = 0;
    uint64_t dst = 0;
    uint32_t dst_cap = 0;
    uint32_t expected_size = 0;
    uint32_t align = 0;
    char asset_path[256]{};
    char fs_path[256]{};
    uint64_t fs_actual = 0;
    int64_t fs_file_size = -1;
    char header_hex[33]{};
    char sha256[65]{};
};

struct Yaz0History {
    static constexpr size_t kCapacity = 32;
    std::mutex lock;
    std::array<Yaz0TraceEntry, kCapacity> entries{};
    uint64_t next_seq = 1;
};

Yaz0History& yaz0_history() {
    static Yaz0History history;
    return history;
}

std::atomic<uint32_t> g_capture_count{0};

void record_trace_entry(const Yaz0CallContext& ctx, const FsReadRecord* fs_rec, const uint8_t* hdr, size_t hdr_len,
                        uint32_t expected_size, uint32_t align, const std::string& sha) {
    auto& h = yaz0_history();
    std::lock_guard lk(h.lock);
    const uint64_t seq = h.next_seq++;
    Yaz0TraceEntry& e = h.entries[(seq - 1) % Yaz0History::kCapacity];
    e = Yaz0TraceEntry{};
    e.seq = seq;
    e.src = ctx.src;
    e.src_size = ctx.src_size;
    e.dst = ctx.dst;
    e.dst_cap = ctx.dst_cap;
    e.expected_size = expected_size;
    e.align = align;
    std::memcpy(e.asset_path, ctx.asset_path, sizeof(e.asset_path));
    if (fs_rec) {
        std::memcpy(e.fs_path, fs_rec->path, sizeof(e.fs_path));
        e.fs_actual = fs_rec->actual;
        e.fs_file_size = fs_rec->file_size;
    }
    const std::string hh = hex_bytes(hdr, std::min<size_t>(hdr_len, 16));
    std::memcpy(e.header_hex, hh.data(), std::min(hh.size(), sizeof(e.header_hex) - 1));
    std::memcpy(e.sha256, sha.data(), std::min(sha.size(), sizeof(e.sha256) - 1));
}

bool trace_yaz0() {
    static const bool on = std::getenv("NX_TRACE_YAZ0") != nullptr;
    return on;
}

#ifdef _WIN32
void ensure_plain_path(const std::filesystem::path& path) {
    for (auto p = path; !p.empty(); p = p.parent_path()) {
        const DWORD attributes = GetFileAttributesW(p.c_str());
        if (attributes == INVALID_FILE_ATTRIBUTES || (attributes & FILE_ATTRIBUTE_REPARSE_POINT))
            throw std::runtime_error("inaccessible or linked yaz0 diagnostic path");
        if (p == p.parent_path()) break;
    }
}

void write_exclusive_file(const std::filesystem::path& path, const void* data, size_t length) {
    HANDLE file = CreateFileW(path.c_str(), GENERIC_WRITE, 0, nullptr, CREATE_NEW, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) throw std::runtime_error("cannot create exclusive yaz0 diagnostic file");
    DWORD written = 0;
    const bool ok = length <= MAXDWORD && WriteFile(file, data, DWORD(length), &written, nullptr) &&
                    written == length && FlushFileBuffers(file);
    CloseHandle(file);
    if (!ok) throw std::runtime_error("cannot write yaz0 diagnostic file");
}
#else
void ensure_plain_path(const std::filesystem::path& path) {
    std::error_code ec;
    if (std::filesystem::is_symlink(path, ec)) throw std::runtime_error("linked yaz0 diagnostic path");
}

void write_exclusive_file(const std::filesystem::path& path, const void* data, size_t length) {
    std::ofstream f(path, std::ios::binary | std::ios::trunc);
    if (!f) throw std::runtime_error("cannot create yaz0 diagnostic file");
    f.write(reinterpret_cast<const char*>(data), std::streamsize(length));
    f.flush();
    if (!f) throw std::runtime_error("cannot write yaz0 diagnostic file");
}
#endif

std::filesystem::path resolve_capture_logs_dir() {
    namespace fs = std::filesystem;
    auto validated_dir = [](const char* raw) -> fs::path {
        if (!raw || !*raw) return {};
        const fs::path input = fs::u8path(raw);
        if (input.empty()) return {};
        for (const auto& part : input)
            if (part == "..") throw std::runtime_error("parent traversal in diagnostic root");
        const fs::path root = fs::absolute(input);
        ensure_plain_path(root);
        if (!fs::is_directory(root)) return {};
        return root;
    };

    if (const char* portable = std::getenv("RECOMPLAUNCHER_DATA"); portable && *portable) {
        const fs::path root = validated_dir(portable);
        if (root.empty()) return {};
        const fs::path parent = root / "logs";
        fs::create_directories(parent);
        ensure_plain_path(parent);
        return parent;
    }

    const std::string data = plat::data_root();
    const fs::path root = validated_dir(data.c_str());
    if (root.empty()) return {};
    const fs::path parent = root.parent_path() / "logs";
    fs::create_directories(parent);
    ensure_plain_path(parent);
    return parent;
}

std::string capture_failure(const Yaz0CallContext& ctx, const Yaz0Validation& v, const FsReadRecord* fs_rec,
                            const uint8_t* staged, size_t staged_len, const std::string& sha) {
    const uint32_t slot = g_capture_count.fetch_add(1, std::memory_order_relaxed);
    if (slot >= kMaxCaptures) return {};
    namespace fs = std::filesystem;
    try {
        const fs::path parent = resolve_capture_logs_dir();
        if (parent.empty()) return {};

        fs::path output;
        const auto stamp = std::chrono::system_clock::now().time_since_epoch().count();
        for (unsigned n = 0; n < 100; ++n) {
            auto candidate = parent / ("yaz0-failure-" + std::to_string(stamp) + "-" + std::to_string(n));
            if (fs::create_directory(candidate)) {
                output = candidate;
                break;
            }
        }
        if (output.empty()) return {};
        ensure_plain_path(output);

        const size_t captured_bytes = std::min<size_t>(staged_len, kMaxCaptureBytes);
        const bool truncated_capture = staged_len > captured_bytes;
        if (staged && captured_bytes > 0) {
            write_exclusive_file(output / "compressed.bin", staged, captured_bytes);
        }

        const std::string hdr_hex = (staged && staged_len > 0) ? hex_bytes(staged, std::min<size_t>(staged_len, 16)) : "";
        std::ostringstream json;
        json << "{\n"
             << "  \"failure_reason\": \"" << yaz0_status_name(v.status) << "\",\n"
             << "  \"asset_path\": \"" << json_escape(ctx.asset_path) << "\",\n"
             << "  \"src\": \"0x" << std::hex << ctx.src << std::dec << "\",\n"
             << "  \"src_size\": " << ctx.src_size << ",\n"
             << "  \"dst\": \"0x" << std::hex << ctx.dst << std::dec << "\",\n"
             << "  \"dst_cap\": " << ctx.dst_cap << ",\n"
             << "  \"caller_lr\": \"0x" << std::hex << ctx.caller_lr << std::dec << "\",\n"
             << "  \"expected_output_bytes\": " << v.expected_size << ",\n"
             << "  \"align\": " << v.align << ",\n"
             << "  \"header_hex\": \"" << hdr_hex << "\",\n"
             << "  \"compressed_sha256\": \"" << sha << "\",\n"
             << "  \"src_offset\": " << v.src_offset << ",\n"
             << "  \"out_pos\": " << v.out_pos << ",\n"
             << "  \"distance\": " << v.distance << ",\n"
             << "  \"run_length\": " << v.run_length << ",\n"
             << "  \"remaining_output\": " << v.remaining_output << ",\n"
             << "  \"captured_bytes\": " << captured_bytes << ",\n"
             << "  \"truncated_capture\": " << (truncated_capture ? "true" : "false") << ",\n";
        if (fs_rec) {
            json << "  \"fs_read\": {\n"
                 << "    \"path\": \"" << json_escape(fs_rec->path) << "\",\n"
                 << "    \"buf\": \"0x" << std::hex << fs_rec->buf << std::dec << "\",\n"
                 << "    \"offset\": " << fs_rec->offset << ",\n"
                 << "    \"requested\": " << fs_rec->requested << ",\n"
                 << "    \"actual\": " << fs_rec->actual << ",\n"
                 << "    \"file_size\": " << fs_rec->file_size << ",\n"
                 << "    \"exact_ptr_match\": " << (fs_rec->buf == ctx.src ? "true" : "false") << "\n"
                 << "  }\n";
        } else {
            json << "  \"fs_read\": null\n";
        }
        json << "}\n";
        const std::string meta = json.str();
        write_exclusive_file(output / "meta.json", meta.data(), meta.size());
        const auto encoded = output.u8string();
        return std::string(encoded.begin(), encoded.end());
    } catch (const std::exception& e) {
        log("yaz0: capture failed: %s", e.what());
    } catch (...) {
        log("yaz0: capture failed");
    }
    return {};
}

[[noreturn]] void abort_with_diagnostic(const Yaz0CallContext& ctx, const Yaz0Validation& v, const FsReadRecord* fs_rec,
                                        const uint8_t* staged, size_t staged_len, const std::string& sha) {
    const std::string cap_dir = capture_failure(ctx, v, fs_rec, staged, staged_len, sha);
    const std::string hdr_hex = (staged && staged_len > 0) ? hex_bytes(staged, std::min<size_t>(staged_len, 16)) : "";
    log("yaz0: ABORTING before invalid decode: reason=%s asset=\"%s\" fs_path=\"%s\" src=%llx src_size=%u "
        "dst=%llx dst_cap=%u expected=%u align=%u hdr=%s sha256=%s src_off=%u out_pos=%u dist=%u run_len=%u rem=%u "
        "fs_actual=%llu fs_size=%lld capture=\"%s\"",
        yaz0_status_name(v.status), ctx.asset_path, fs_rec ? fs_rec->path : "",
        (unsigned long long)ctx.src, ctx.src_size, (unsigned long long)ctx.dst, ctx.dst_cap,
        v.expected_size, v.align, hdr_hex.c_str(), sha.c_str(),
        v.src_offset, v.out_pos, v.distance, v.run_length, v.remaining_output,
        fs_rec ? (unsigned long long)fs_rec->actual : 0ull,
        fs_rec ? (long long)fs_rec->file_size : -1ll,
        cap_dir.c_str());
    fatal("yaz0: %s on asset \"%s\" (src_off=%u, out_pos=%u, expected=%u, dst_cap=%u, src_size=%u)",
          yaz0_status_name(v.status), ctx.asset_path[0] ? ctx.asset_path : (fs_rec ? fs_rec->path : "<unknown>"),
          v.src_offset, v.out_pos, v.expected_size, ctx.dst_cap, ctx.src_size);
}

}  // namespace

Yaz0Validation validate_yaz0_stream(const uint8_t* src, uint32_t src_size, uint32_t dst_cap) {
    Yaz0Validation r{};
    if (!src) {
        r.status = Yaz0Status::NullPointer;
        return r;
    }
    if (src_size < 16u) {
        r.status = Yaz0Status::TruncatedHeader;
        return r;
    }
    if (src[0] != 'Y' || src[1] != 'a' || src[2] != 'z' || src[3] != '0') {
        r.status = Yaz0Status::BadMagic;
        return r;
    }
    r.expected_size = read_be32(src + 4);
    r.align = read_be32(src + 8);
    if (r.expected_size > dst_cap) {
        r.status = Yaz0Status::OutputExceedsCapacity;
        r.remaining_output = r.expected_size;
        return r;
    }

    uint32_t pos = 16u;
    uint32_t out_pos = 0u;
    while (out_pos < r.expected_size) {
        if (pos >= src_size) {
            r.status = Yaz0Status::TruncatedInput;
            r.src_offset = pos;
            r.out_pos = out_pos;
            r.remaining_output = r.expected_size - out_pos;
            return r;
        }
        const uint8_t flags = src[pos++];
        for (int bit = 7; bit >= 0; --bit) {
            if (out_pos == r.expected_size) break;
            if ((flags & (1u << bit)) != 0u) {
                if (pos >= src_size) {
                    r.status = Yaz0Status::TruncatedInput;
                    r.src_offset = pos;
                    r.out_pos = out_pos;
                    r.remaining_output = r.expected_size - out_pos;
                    return r;
                }
                ++pos;
                ++out_pos;
            } else {
                const uint32_t run_offset = pos;
                if (pos + 2u > src_size) {
                    r.status = Yaz0Status::TruncatedInput;
                    r.src_offset = pos;
                    r.out_pos = out_pos;
                    r.remaining_output = r.expected_size - out_pos;
                    return r;
                }
                const uint8_t b0 = src[pos++];
                const uint8_t b1 = src[pos++];
                const uint32_t nibble = b0 >> 4;
                const uint32_t distance = ((uint32_t(b0 & 0x0Fu) << 8) | uint32_t(b1)) + 1u;
                uint32_t length = nibble + 2u;
                if (nibble == 0u) {
                    if (pos >= src_size) {
                        r.status = Yaz0Status::TruncatedInput;
                        r.src_offset = pos;
                        r.out_pos = out_pos;
                        r.distance = distance;
                        r.remaining_output = r.expected_size - out_pos;
                        return r;
                    }
                    length = uint32_t(src[pos++]) + 18u;
                }
                if (distance > out_pos) {
                    r.status = Yaz0Status::InvalidBackreferenceDistance;
                    r.src_offset = run_offset;
                    r.out_pos = out_pos;
                    r.distance = distance;
                    r.run_length = length;
                    r.remaining_output = r.expected_size - out_pos;
                    return r;
                }
                const uint32_t remaining = r.expected_size - out_pos;
                if (length > remaining || length > (dst_cap - out_pos)) {
                    r.status = Yaz0Status::RunLengthOverflow;
                    r.src_offset = run_offset;
                    r.out_pos = out_pos;
                    r.distance = distance;
                    r.run_length = length;
                    r.remaining_output = remaining;
                    return r;
                }
                out_pos += length;
            }
        }
    }
    r.src_offset = pos;
    r.out_pos = out_pos;
    return r;
}

void yaz0_note_asset(uint64_t safe_string_ptr, uint64_t src, uint32_t src_size) {
    t_asset_hint = AssetHint{};
    t_asset_hint.src = src;
    t_asset_hint.src_size = src_size;
    if (!safe_string_ptr) return;
    uint64_t str_ptr = 0;
    if (!safe_read_bytes(safe_string_ptr + 8ull, &str_ptr, sizeof str_ptr) || !str_ptr) return;
    for (size_t i = 0; i < sizeof(t_asset_hint.path) - 1; ++i) {
        char ch = '\0';
        if (!safe_read_bytes(str_ptr + i, &ch, 1) || ch == '\0') break;
        t_asset_hint.path[i] = ch;
    }
}

Yaz0CallContext yaz0_enter(CPU& c) {
    Yaz0CallContext ctx{};
    SlowLoadScope load_scope(SlowLoadKind::Yaz0Snapshot,ctx.asset_path,uint32_t(c.x[3]));
    ctx.dst = c.x[0];
    ctx.dst_cap = uint32_t(c.x[1]);
    ctx.src = c.x[2];
    ctx.src_size = uint32_t(c.x[3]);
    ctx.caller_lr = c.x[30];
    if (t_asset_hint.src == ctx.src && t_asset_hint.src_size == ctx.src_size) {
        std::memcpy(ctx.asset_path, t_asset_hint.path, sizeof(ctx.asset_path));
    }
    t_asset_hint = AssetHint{};

    const auto best_effort_prefix = [&](std::vector<uint8_t>& out, size_t max_bytes) {
        if (!ctx.src || !ctx.src_size || !max_bytes) return;
        const size_t n = std::min<size_t>(ctx.src_size, max_bytes);
        out.resize(n);
        if (!safe_read_bytes(ctx.src, out.data(), n)) out.clear();
    };

    if (!ctx.dst || !ctx.src || ctx.src_size < 16u) {
        FsReadRecord fs_rec{};
        const bool has_fs = fs_lookup_read(ctx.src, fs_rec);
        best_effort_prefix(ctx.staged, kMaxCopyBytes);
        if (!ctx.staged.empty()) ctx.sha256 = sha256_hex(ctx.staged.data(), ctx.staged.size());
        Yaz0Validation v{};
        v.status = (!ctx.dst || !ctx.src) ? Yaz0Status::NullPointer : Yaz0Status::TruncatedHeader;
        if (ctx.staged.size() >= 8) {
            v.expected_size = read_be32(ctx.staged.data() + 4);
            if (ctx.staged.size() >= 12) v.align = read_be32(ctx.staged.data() + 8);
        }
        record_trace_entry(ctx, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), v.expected_size,
                           v.align, ctx.sha256);
        abort_with_diagnostic(ctx, v, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), ctx.sha256);
    }

    if (ctx.src_size > kMaxCopyBytes) {
        FsReadRecord fs_rec{};
        const bool has_fs = fs_lookup_read(ctx.src, fs_rec);
        best_effort_prefix(ctx.staged, 16u);
        Yaz0Validation v{};
        v.status = Yaz0Status::SourceTooLarge;
        if (ctx.staged.size() >= 12) {
            v.expected_size = read_be32(ctx.staged.data() + 4);
            v.align = read_be32(ctx.staged.data() + 8);
        }
        record_trace_entry(ctx, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), v.expected_size,
                           v.align, "");
        abort_with_diagnostic(ctx, v, has_fs ? &fs_rec : nullptr, nullptr, 0, "");
    }

    // Snapshot the full compressed source before the original wrapper reads any header bytes.
    ctx.staged.resize(ctx.src_size);
    if (!safe_read_bytes(ctx.src, ctx.staged.data(), ctx.staged.size())) {
        ctx.staged.clear();
        FsReadRecord fs_rec{};
        const bool has_fs = fs_lookup_read(ctx.src, fs_rec);
        best_effort_prefix(ctx.staged, 16u);
        Yaz0Validation v{};
        v.status = Yaz0Status::UnreadableSource;
        if (ctx.staged.size() >= 12) {
            v.expected_size = read_be32(ctx.staged.data() + 4);
            v.align = read_be32(ctx.staged.data() + 8);
        }
        record_trace_entry(ctx, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), v.expected_size,
                           v.align, "");
        abort_with_diagnostic(ctx, v, has_fs ? &fs_rec : nullptr, nullptr, 0, "");
    }

    ctx.sha256 = sha256_hex(ctx.staged.data(), ctx.staged.size());
    // Direct the wrapper's own header reads to the verified snapshot rather than raw guest memory.
    c.x[2] = reinterpret_cast<uint64_t>(ctx.staged.data());
    return ctx;
}

void yaz0_report_header_error(const Yaz0CallContext& ctx, int32_t code) {
    FsReadRecord fs_rec{};
    const bool has_fs = fs_lookup_read(ctx.src, fs_rec);
    Yaz0Validation v{};
    v.status = (code == -2) ? Yaz0Status::OutputExceedsCapacity : Yaz0Status::BadMagic;
    if (ctx.staged.size() >= 12) {
        v.expected_size = read_be32(ctx.staged.data() + 4);
        v.align = read_be32(ctx.staged.data() + 8);
        v.remaining_output = v.expected_size;
    }
    record_trace_entry(ctx, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), v.expected_size, v.align,
                       ctx.sha256);
    abort_with_diagnostic(ctx, v, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), ctx.sha256);
}

void yaz0_guarded_decode(CPU& c, const Yaz0CallContext& ctx, Fn decode_fn) {
    SlowLoadScope load_scope(SlowLoadKind::Yaz0Decode,ctx.asset_path,ctx.src_size);
    FsReadRecord fs_rec{};
    const bool has_fs = fs_lookup_read(ctx.src, fs_rec);
    if (ctx.staged.size() != ctx.src_size) {
        Yaz0Validation v{};
        v.status = Yaz0Status::UnreadableSource;
        abort_with_diagnostic(ctx, v, has_fs ? &fs_rec : nullptr, nullptr, 0, "");
    }

    const Yaz0Validation v = validate_yaz0_stream(ctx.staged.data(), ctx.src_size, ctx.dst_cap);
    record_trace_entry(ctx, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), v.expected_size, v.align,
                       ctx.sha256);

    if (trace_yaz0()) {
        log("yaz0: entry asset=\"%s\" fs_path=\"%s\" src=%llx src_size=%u dst=%llx dst_cap=%u expected=%u align=%u sha256=%s",
            ctx.asset_path, has_fs ? fs_rec.path : "", (unsigned long long)ctx.src, ctx.src_size,
            (unsigned long long)ctx.dst, ctx.dst_cap, v.expected_size, v.align, ctx.sha256.c_str());
    }

    if (v.status != Yaz0Status::Ok) {
        abort_with_diagnostic(ctx, v, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), ctx.sha256);
    }

    if (v.expected_size == 0u) {
        c.x[0] = 0ull;
        return;
    }

    c.x[0] = ctx.dst;
    c.x[1] = reinterpret_cast<uint64_t>(ctx.staged.data());
    decode_fn(c);

    if (uint32_t(c.x[0]) != v.expected_size) {
        Yaz0Validation err = v;
        err.status = Yaz0Status::DecoderMismatch;
        err.out_pos = uint32_t(c.x[0]);
        abort_with_diagnostic(ctx, err, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), ctx.sha256);
    }

    std::vector<uint8_t> post_src(ctx.src_size);
    if (!safe_read_bytes(ctx.src, post_src.data(), post_src.size()) ||
        std::memcmp(post_src.data(), ctx.staged.data(), ctx.staged.size()) != 0) {
        Yaz0Validation err = v;
        err.status = Yaz0Status::ConcurrentMutation;
        abort_with_diagnostic(ctx, err, has_fs ? &fs_rec : nullptr, ctx.staged.data(), ctx.staged.size(), ctx.sha256);
    }
    apply_pc_button_prompts(ctx.dst, v.expected_size);
}

}  // namespace nx
