// to compile: g++ -std=c++17 -O2 -o main main.cpp -lpthread

#include <iostream>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <chrono>
#include <atomic>
#include <mutex>
#include <vector>
#include <map>
#include <algorithm>
#include <cstdint>
#include <cstring>
#include <memory>
#include <unordered_map>
#include <unordered_set>
#include <fstream>
#include <filesystem>
#include <queue>
#include <condition_variable>
#include <iomanip>
#include <ctime>
#include <random>

// CLI text colors
#define COLOR_GREEN  "\033[0;32m"
#define COLOR_YELLOW "\033[0;33m"
#define COLOR_CYAN   "\033[0;36m"
#define RESET_COLOR  "\033[0m"

#ifdef _WIN32
#include <windows.h>
void enable_ansi() {
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD mode = 0;
    GetConsoleMode(h, &mode);
    SetConsoleMode(h, mode | ENABLE_VIRTUAL_TERMINAL_PROCESSING);
}
#endif

std::mutex console_mutex; // sync console output

constexpr uint32_t SYMTAB_BYTES = 64;
constexpr uint32_t MAX_VARS     = SYMTAB_BYTES / 2;
constexpr uint32_t MEM_MIN      = 64;
constexpr uint32_t MEM_MAX      = 65536;
// 1-50 instructions per process for screen -s
constexpr size_t SCREEN_C_MIN_INS = 1;
constexpr size_t SCREEN_C_MAX_INS = 50;

constexpr const char* BACKING_STORE_PATH = "csopesy-backing-store.txt";

// will use config.txt to set these values
struct Config {
    int num_cpu = 4;
    std::string scheduler = "rr";
    uint32_t quantum_cycles = 5;
    uint32_t batch_process_freq = 1;
    uint32_t min_ins = 1000; 
    uint32_t max_ins = 2000;
    uint32_t delay_per_exec = 0;

    uint32_t max_overall_mem = 16384;
    uint32_t mem_per_frame = 256;
    uint32_t min_mem_per_proc = 64;
    uint32_t max_mem_per_proc = 1024;
};

Config g_config;
bool   g_initialized = false;

std::atomic<int> g_pid_counter{1};

// parse 
bool parse_uint(const std::string& s, uint64_t lo, uint64_t hi, uint64_t& out) {
    if (s.empty() || s.size() > 10) {
        return false;
    }
    for (char ch : s) {
        if (ch < '0' || ch > '9') {
            return false;
        }
    }
    uint64_t v = std::stoull(s);
    if (v < lo || v > hi) {
        return false;
    }
    out = v;
    return true;
}

bool is_pow2(uint64_t v) { return v != 0 && (v & (v - 1)) == 0; }

bool parse_mem_pow2(const std::string& s, uint64_t& out) {
    return parse_uint(s, MEM_MIN, MEM_MAX, out) && is_pow2(out);
}

bool load_config(const std::string& path, Config& out) {
    std::ifstream file(path);
    if (!file.is_open()) {
        return false;
    }

    constexpr uint64_t U32_MAX = 0xFFFFFFFFull; // 2^32 - 1 (largest value a uint32_t holds)

    std::string key, val;
    while (file >> key >> val) {
        if (val.size() >= 2 && val.front() == '"' && val.back() == '"') {
            val = val.substr(1, val.size() - 2);
        }

        uint64_t n = 0;
        bool known = true, ok = true;

        if (key == "num-cpu" || key == "num_cpu") {
            if ((ok = parse_uint(val, 1, 128, n))) out.num_cpu = static_cast<int>(n);
        } else if (key == "scheduler") {
            if ((ok = (val == "fcfs" || val == "rr"))) out.scheduler = val;
        } else if (key == "quantum-cycles" || key == "quantum_cycles") {
            if ((ok = parse_uint(val, 1, U32_MAX, n))) out.quantum_cycles = static_cast<uint32_t>(n);
        } else if (key == "batch-process-freq" || key == "batch_process_freq") {
            if ((ok = parse_uint(val, 1, U32_MAX, n))) out.batch_process_freq = static_cast<uint32_t>(n);
        } else if (key == "min-ins" || key == "min_ins") {
            if ((ok = parse_uint(val, 1, U32_MAX, n))) out.min_ins = static_cast<uint32_t>(n);
        } else if (key == "max-ins" || key == "max_ins") {
            if ((ok = parse_uint(val, 1, U32_MAX, n))) out.max_ins = static_cast<uint32_t>(n);
        } else if (key == "delays-per-exec" || key == "delay-per-exec" || key == "delay_per_exec") {
            if ((ok = parse_uint(val, 0, U32_MAX, n))) out.delay_per_exec = static_cast<uint32_t>(n);
        } else if (key == "max-overall-mem" || key == "max_overall_mem") {
            if ((ok = parse_mem_pow2(val, n))) out.max_overall_mem = static_cast<uint32_t>(n);
        } else if (key == "mem-per-frame" || key == "mem_per_frame") {
            if ((ok = parse_mem_pow2(val, n))) out.mem_per_frame = static_cast<uint32_t>(n);
        } else if (key == "min-mem-per-proc" || key == "min_mem_per_proc") {
            if ((ok = parse_mem_pow2(val, n))) out.min_mem_per_proc = static_cast<uint32_t>(n);
        } else if (key == "max-mem-per-proc" || key == "max_mem_per_proc") {
            if ((ok = parse_mem_pow2(val, n))) out.max_mem_per_proc = static_cast<uint32_t>(n);
        } else {
            known = false;
        }

        // invalid values keep the default; tell the user instead of failing silently
        if (known && !ok) {
            std::cout << "Warning: invalid value '" << val << "' for '" << key
                      << "' in " << path << ", keeping default.\n";
        }
    }

    if (out.min_ins > out.max_ins) {
        std::cout << "Error: Inconsistent instruction limits (min-ins=" << out.min_ins
                << " > max-ins=" << out.max_ins << "). Reverting to default instruction limits.\n";
        out.min_ins = Config{}.min_ins;
        out.max_ins = Config{}.max_ins;
    }
    if (out.min_mem_per_proc > out.max_mem_per_proc) {
        std::cout << "Error: Inconsistent per-process memory limits (min-mem-per-proc=" << out.min_mem_per_proc
                  << " > max-mem-per-proc=" << out.max_mem_per_proc << "). Reverting to defaults.\n";
        out.min_mem_per_proc = Config{}.min_mem_per_proc;
        out.max_mem_per_proc = Config{}.max_mem_per_proc;
    }
    if (out.mem_per_frame > out.max_overall_mem) {
        std::cout << "Error: mem-per-frame (" << out.mem_per_frame << ") exceeds max-overall-mem ("
                  << out.max_overall_mem << "). Reverting memory settings to defaults.\n";
        out.max_overall_mem = Config{}.max_overall_mem;
        out.mem_per_frame   = Config{}.mem_per_frame;
    }
    return true;
}

// Process
enum class InsType { PRINT, DECLARE, ADD, SUBTRACT, SLEEP, FOR, READ, WRITE };

struct Operand {
    bool is_var = false;
    std::string name;
    uint16_t value = 0;
};

struct Instruction {
    InsType type;
    std::string var; // DECLARE/ADD/SUBTRACT/READ: destination variable
    Operand a, b; // operands (WRITE: a = value to write)
    std::string msg;
    std::string print_var;
    uint8_t sleep = 0;
    std::vector<Instruction> body;
    uint32_t repeats = 0;
    uint32_t addr = 0; // READ/WRITE: virtual address within the process's memory
    size_t line = 0;
};

enum class State { READY, RUNNING, SLEEPING, FINISHED };

struct LogEntry { std::string timestamp; int core; std::string msg; };

struct Frame { 
    const std::vector<Instruction>* body = nullptr;
    size_t id = 0;
    uint32_t remaining = 1;
};

// one page table entry
struct PageEntry {
    bool valid = false;   // is the page currently in a physical frame?
    uint32_t frame = 0;       // physical frame index (only meaningful if valid)
    bool dirty = false;   // must be written to the backing store when evicted
};

struct Process {
    int id = 0;
    std::string name;
    std::vector<Instruction> instructions;
    size_t pc = 0;
    size_t line_count = 0;
    std::vector<LogEntry> logs;
    State state = State::READY;
    int core = -1;
    std::string start_time, end_time;
    uint64_t wake_tick = 0;
    uint32_t quantum_used = 0;
    std::mutex  m;
    std::vector<Frame> stack;

    // memory
    uint32_t mem_size = MEM_MIN;
    std::vector<std::string> symtab;
    std::vector<PageEntry> pages;
    bool violated = false;
    std::string violation_time; 
    uint32_t violation_addr = 0;
};
using ProcPtr = std::shared_ptr<Process>;

// process generator used by scheduler-start / scheduler-stop
std::atomic<bool> g_generating{false};

// Helpers
void print_message(const std::string& msg) {
    std::lock_guard<std::mutex> lock(console_mutex);
    std::cout << msg << "\n" << std::flush;
}

void print_banner() {
    std::cout << COLOR_CYAN <<
R"(+------------------------------------------------------------------+
| __        _______ _     ____ ___  __  __ _____   _____ ___     |
| \ \      / / ____| |   / ___/ _ \|  \/  | ____| |_   _/ _ \    |
|  \ \ /\ / /|  _| | |  | |  | | | | |\/| |  _|     | || | | |   |
|   \ V  V / | |___| |__| |__| |_| | |  | | |___    | || |_| |   |
|    \_/\_/  |_____|_____\____\___/|_|  |_|_____|   |_| \___/    |
|                                                                |
|   ____ ____   ___  ____  _____ ______   __  __  __  ___  ____  |
|  / ___/ ___| / _ \|  _ \| ____/ ___\ \ / / |  \/  |/ _ \|___ \ |
| | |   \___ \| | | | |_) |  _| \___ \\ V /  | |\/| | | | | __) ||
| | |___ ___) | |_| |  __/| |___ ___) || |   | |  | | |_| |/ __/ |
|  \____|____/ \___/|_|   |_____|____/ |_|   |_|  |_|\___/|_____||
+------------------------------------------------------------------+
)" << RESET_COLOR << std::flush;
}

void print_welcome() {
    std::cout << COLOR_YELLOW << "Welcome to CSOPESY Multitasking OS!\n\n"
              << "Developers:\n" << COLOR_GREEN
              << "Austria, Ma. Alexandria\n"
              << "De Leon, Sofia Ysabela\n"
              << "Guererro, Laura Mae\n"
              << "Patricio, Anne Beatriz\n\n"
              << COLOR_YELLOW << "Last updated: 2026-12-02\n"
              << RESET_COLOR << "----------------------------------------\n";
}

void clear_screen() { std::cout << "\033[2J\033[H" << std::flush; }

static std::tm local_tm_now() {
    std::time_t tt = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm tm_buf;
#ifdef _WIN32
    localtime_s(&tm_buf, &tt);
#else
    localtime_r(&tt, &tm_buf);
#endif
    return tm_buf;
}

std::string get_current_timestamp() {
    std::tm tm_buf = local_tm_now();
    char buf[64];
    std::strftime(buf, sizeof(buf), "(%m/%d/%Y %I:%M:%S%p)", &tm_buf);
    return std::string(buf);
}

std::string get_hms() {
    std::tm tm_buf = local_tm_now();
    char buf[16];
    std::strftime(buf, sizeof(buf), "%H:%M:%S", &tm_buf);
    return std::string(buf);
}

std::string to_hex(uint32_t v) {
    std::ostringstream os;
    os << "0x" << std::uppercase << std::hex << v;
    return os.str();
}

inline int random_int(int low, int high) {
    static thread_local std::mt19937 rng(std::random_device{}());
    std::uniform_int_distribution<int> dist(low, high);
    return dist(rng);
}

std::string trim(const std::string& s) {
    size_t a = s.find_first_not_of(" \t\r\n");
    if (a == std::string::npos) return "";
    size_t b = s.find_last_not_of(" \t\r\n");
    return s.substr(a, b - a + 1);
}

// generates a randomized operand (either an existing variable or a uint16 immediate)
Operand generate_random_operand(const std::vector<std::string>& var_pool) {
    Operand op;
    if (!var_pool.empty() && random_int(0, 1) == 0) {
        op.is_var = true;
        op.name = var_pool[random_int(0, static_cast<int>(var_pool.size()) - 1)];
    } else {
        op.is_var = false;
        op.value = static_cast<uint16_t>(random_int(0, 100));
    }
    return op;
}

// random instruction generator with nested FOR loops
Instruction generate_random_instruction(const std::string& proc_name, std::vector<std::string>& var_pool, int depth = 0) {
    Instruction ins;

    // Pick instruction type: 0: PRINT, 1: DECLARE, 2: ADD, 3: SUBTRACT, 4: SLEEP, 5: FOR
    int max_type = (depth < 3) ? 5 : 4;
    int type_idx = random_int(0, max_type);

    switch (type_idx) {
        case 0: {
            ins.type = InsType::PRINT;
            ins.msg = "Hello world from " + proc_name + "!";
            break;
        }
        case 1: {
            ins.type = InsType::DECLARE;
            ins.var = "var_" + std::to_string(var_pool.size() + 1);
            ins.a.is_var = false;
            ins.a.value = static_cast<uint16_t>(random_int(0, 1000));
            var_pool.push_back(ins.var);
            break;
        }
        case 2:
        case 3: {
            ins.type = (type_idx == 2) ? InsType::ADD : InsType::SUBTRACT;
            if (var_pool.empty()) {
                ins.var = "var_1";
                var_pool.push_back(ins.var);
            } else {
                ins.var = var_pool[random_int(0, static_cast<int>(var_pool.size()) - 1)];
            }
            ins.a = generate_random_operand(var_pool);
            ins.b = generate_random_operand(var_pool);
            break;
        }
        case 4: {
            ins.type = InsType::SLEEP;
            ins.sleep = static_cast<uint8_t>(random_int(1, 5));
            break;
        }
        case 5: {
            ins.type = InsType::FOR;
            ins.repeats = static_cast<uint32_t>(random_int(2, 4));
            int body_size = random_int(1, 3);
            for (int i = 0; i < body_size; ++i) {
                ins.body.push_back(generate_random_instruction(proc_name, var_pool, depth + 1));
            }
            break;
        }
    }
    return ins;
}

// assign line nums to instructions
void num_lines(std::vector<Instruction>& ins_list, size_t& next) {
    for (auto& ins : ins_list) {
        ins.line = next++;
        if (ins.type == InsType::FOR) {
            num_lines(ins.body, next);
        }
    }
}

// Recursively counts total code lines represented by instructions (including loop bodies)
size_t count_instruction_lines(const std::vector<Instruction>& ins_list) {
    size_t total = 0;
    for (const auto& ins : ins_list) {
        total++;
        if (ins.type == InsType::FOR) {
            total += count_instruction_lines(ins.body);
        }
    }
    return total;
}

// memory  maanager
struct FrameInfo {
    int pid = -1;
    uint32_t page = 0;
    uint64_t last_used = 0;
};

struct BackingEntry {
    std::string name;
    std::vector<uint8_t> data;
};

struct MemoryManager {
    uint32_t frame_size = 0;
    uint32_t num_frames = 0;
    std::vector<uint8_t> phys; 
    std::vector<FrameInfo> frames;
    std::map<std::pair<int, uint32_t>, BackingEntry> backing;
    std::unordered_map<int, Process*> owners;
    uint64_t clock = 0;
    uint64_t paged_in = 0, paged_out = 0;
    bool backing_dirty = false;

    void init(uint32_t total_bytes, uint32_t fsize) {
        frame_size = fsize;
        num_frames = total_bytes / fsize;
        phys.assign(static_cast<size_t>(num_frames) * frame_size, 0);
        frames.assign(num_frames, FrameInfo{});
        backing.clear();
        owners.clear();
        clock = paged_in = paged_out = 0;
        flush_backing(true);   // create/truncate csopesy-backing-store.txt
    }

    uint32_t total_bytes() const { return num_frames * frame_size; }
    uint32_t used_frames() const {
        uint32_t n = 0;
        for (const auto& f : frames) if (f.pid >= 0) ++n;
        return n;
    }
    uint32_t pages_for(uint32_t mem_size) const { return (mem_size + frame_size - 1) / frame_size; }

    void register_proc(Process* p) {
        owners[p->id] = p;
        p->pages.assign(pages_for(p->mem_size), PageEntry{});
    }

    // properly release all physical frames and backing store pages belonging to process p
    void release(Process& p) {
        for (uint32_t i = 0; i < frames.size(); ++i) {
            if (frames[i].pid == p.id) {
                std::memset(
                    phys.data() + static_cast<size_t>(i) * frame_size,
                    0,
                    frame_size
                );
                frames[i] = FrameInfo{};
            }
        }

        for (auto& e : p.pages) {
            e.valid = false;
            e.frame = 0;
            e.dirty = false;
        }

        for (auto it = backing.begin(); it != backing.end();) {
            if (it->first.first == p.id) {
                it = backing.erase(it);
                backing_dirty = true;
            } else {
                ++it;
            }
        }

        owners.erase(p.id);
        flush_backing(false);
    }


    uint32_t resident_pages(const Process& p) const {
        uint32_t n = 0;
        for (const auto& e : p.pages) if (e.valid) ++n;
        return n;
    }

    // Evict the frame's page: write it to the backing store if needed, invalidate the owner's PTE.
    void evict(uint32_t fi) {
        FrameInfo& f = frames[fi];
        auto oit = owners.find(f.pid);
        if (oit != owners.end()) {
            Process* o = oit->second;
            PageEntry& e = o->pages[f.page];
            if (e.dirty) {
                BackingEntry be;
                be.name = o->name;
                be.data.assign(phys.begin() + static_cast<size_t>(fi) * frame_size,
                               phys.begin() + static_cast<size_t>(fi + 1) * frame_size);
                backing[{o->id, f.page}] = std::move(be);
                backing_dirty = true;
                flush_backing(true);
            }
            e.valid = false;
            e.dirty = false;
        }
        ++paged_out;
        f = FrameInfo{};
    }

    // Bring (p, page) into a frame. Never evicts pages listed in `pinned` that belong to p
    bool load_page(Process& p, uint32_t page, const std::vector<uint32_t>& pinned) {
       // check for invalid page num
        if (page >= p.pages.size() || frame_size == 0 || num_frames == 0) {
            return false;
        }
        
        int fi = -1;
        for (uint32_t i = 0; i < num_frames; ++i)
            if (frames[i].pid < 0) { 
                fi = static_cast<int>(i); 
                break; 
            }

        if (fi < 0) {
            uint64_t best = UINT64_MAX;
            for (uint32_t i = 0; i < num_frames; ++i) {
                const FrameInfo& f = frames[i];
                if (f.pid == p.id && std::find(pinned.begin(), pinned.end(), f.page) != pinned.end()) {
                    continue;
                }
                if (f.last_used < best) { 
                    best = f.last_used; 
                    fi = static_cast<int>(i); 
                }
            }
            if (fi < 0) return false;
            evict(static_cast<uint32_t>(fi));
        }

        uint8_t* dst = &phys[static_cast<size_t>(fi) * frame_size];
        PageEntry& e = p.pages[page];
        auto it = backing.find({p.id, page});
        if (it != backing.end()) {
            // Restore the page from the backing store
            if (it->second.data.size() != frame_size) {
                return false;
            }

            std::memcpy(dst, it->second.data.data(), frame_size);

            backing.erase(it);
            backing_dirty = true;

            // The restored page is now in physical memory
            e.dirty = true;
        } else {
            // New page: initialize its contents to zero
            std::memset(dst, 0, frame_size);
            e.dirty = false;
        }
        frames[fi] = FrameInfo{p.id, page, ++clock};
        e.valid = true;
        e.frame = static_cast<uint32_t>(fi);
        ++paged_in;
        return true;
    }

    enum class Ensure { OK, FAULT, IMPOSSIBLE };

    Ensure ensure_resident(Process& p, const std::vector<uint32_t>& need) {
        if (need.size() > num_frames) return Ensure::IMPOSSIBLE;
        bool faulted = false;
        for (uint32_t pg : need) {
            if (p.pages[pg].valid) { frames[p.pages[pg].frame].last_used = ++clock; continue; }
            faulted = true;
            if (!load_page(p, pg, need)) return Ensure::IMPOSSIBLE;
        }
        return faulted ? Ensure::FAULT : Ensure::OK;
    }

    uint8_t read_byte(Process& p, uint32_t addr) {
        PageEntry& e = p.pages[addr / frame_size];
        frames[e.frame].last_used = ++clock;
        return phys[static_cast<size_t>(e.frame) * frame_size + addr % frame_size];
    }
    void write_byte(Process& p, uint32_t addr, uint8_t v) {
        PageEntry& e = p.pages[addr / frame_size];
        frames[e.frame].last_used = ++clock;
        e.dirty = true;
        phys[static_cast<size_t>(e.frame) * frame_size + addr % frame_size] = v;
    }

    // dump swapped-out pages to csopesy-backing-store.txt (text, hex bytes, little-endian memory order)
    void flush_backing(bool force = false) {
        if (!force && !backing_dirty) return;
        std::ofstream out(BACKING_STORE_PATH, std::ios::trunc);
        if (!out) return;
        out << "# CSOPESY backing store | page size = " << frame_size << " bytes | pages stored = "
            << backing.size() << "\n";
        for (const auto& [key, be] : backing) {
            out << "PID " << key.first << " (" << be.name << ") PAGE " << key.second << " :";
            out << std::hex << std::setfill('0');
            for (uint8_t b : be.data) out << ' ' << std::setw(2) << static_cast<int>(b);
            out << std::dec << std::setfill(' ') << "\n";
        }
        backing_dirty = false;
    }
};

MemoryManager g_mem;

// Vairables
int get_slot(Process& p, const std::string& name, bool create) {
    for (size_t i = 0; i < p.symtab.size(); ++i)
        if (p.symtab[i] == name) return static_cast<int>(i);
    if (create && p.symtab.size() < MAX_VARS) {
        p.symtab.push_back(name);
        return static_cast<int>(p.symtab.size() - 1);
    }
    return -1;   // not found / table full
}

uint16_t read_u16(Process& p, uint32_t addr) {
    uint16_t lo = g_mem.read_byte(p, addr);
    uint16_t hi = g_mem.read_byte(p, addr + 1);
    return static_cast<uint16_t>(lo | (hi << 8));
}

void write_u16(Process& p, uint32_t addr, uint16_t v) {
    g_mem.write_byte(p, addr,     static_cast<uint8_t>(v & 0xFF));
    g_mem.write_byte(p, addr + 1, static_cast<uint8_t>(v >> 8));
}

uint16_t var_get(Process& p, const std::string& name) {
    int s = get_slot(p, name, true); // undeclared variables auto-declare as 0 (as in MO1)
    return s < 0 ? 0 : read_u16(p, static_cast<uint32_t>(s) * 2);
}

bool var_set(Process& p, const std::string& name, uint16_t v) {
    int s = get_slot(p, name, true);
    if (s < 0) return false; // 32-variable limit reached: instruction is ignored
    write_u16(p, static_cast<uint32_t>(s) * 2, v);
    return true;
}

uint16_t operand_value(Process& p, const Operand& op) {
    if (!op.is_var) return op.value;
    return var_get(p, op.name);
}

uint16_t clamp_u16(int64_t v) {
    if (v < 0) return 0;
    if (v > 65535) return 65535;
    return static_cast<uint16_t>(v);
}


ProcPtr make_process_shell(const std::string& name, uint32_t mem_size) {
    auto proc = std::make_shared<Process>();
    proc->id = g_pid_counter.fetch_add(1);
    proc->name = name;
    proc->state = State::READY;
    proc->pc = 0;
    proc->mem_size = mem_size;
    return proc;
}

void finalize_process(const ProcPtr& proc) {
    proc->line_count = proc->instructions.size();
    size_t next_line = 1;
    num_lines(proc->instructions, next_line);
    proc->stack.push_back(Frame{&proc->instructions, 0, 1});
}

// random power of 2 in [min_mem_per_proc, max_mem_per_proc]
uint32_t random_proc_mem() {
    auto lg = [](uint32_t v) { int n = 0; while (v > 1) { v >>= 1; ++n; } return n; };
    int e = random_int(lg(g_config.min_mem_per_proc), lg(g_config.max_mem_per_proc));
    return 1u << e;
}

// process made by scheduler-start / screen -s: random PRINT / ADD / WRITE / READ instructions
ProcPtr generate_dummy_process(const std::string& name, uint32_t mem_size) {
    auto proc = make_process_shell(name, mem_size);
    proc->symtab.push_back("x");   // "x" = 0 lives in slot 0

    uint32_t target_ins = (g_config.max_ins > g_config.min_ins)
                          ? random_int(g_config.min_ins, g_config.max_ins)
                          : g_config.min_ins;
    if (target_ins == 0) target_ins = 1;
    proc->instructions.reserve(target_ins);

    const bool has_data = mem_size >= SYMTAB_BYTES + 2;
    auto random_addr = [&]() -> uint32_t {
        int slots = static_cast<int>((mem_size - SYMTAB_BYTES) / 2);
        return SYMTAB_BYTES + 2u * static_cast<uint32_t>(random_int(0, slots - 1));
    };

    for (uint32_t i = 0; i < target_ins; ++i) {
        Instruction ins;
        int pick = random_int(0, 9);
        if (!has_data && pick >= 6) pick = pick % 6;
        if (pick <= 2) {
            ins.type = InsType::PRINT;
            ins.msg = "Value from: ";
            ins.print_var = "x";
        } else if (pick <= 5) {
            ins.type = InsType::ADD;
            ins.var = "x";
            ins.a.is_var = true;  ins.a.name = "x";
            ins.b.is_var = false; ins.b.value = static_cast<uint16_t>(random_int(1, 10));
        } else if (pick <= 7) {
            ins.type = InsType::WRITE;
            ins.addr = random_addr();
            ins.a.is_var = true; ins.a.name = "x";
        } else {
            ins.type = InsType::READ;
            ins.var = "v" + std::to_string(random_int(1, 6));
            ins.addr = random_addr();
        }
        proc->instructions.push_back(std::move(ins));
    }
    finalize_process(proc);
    return proc;
}

// screen -c : user-defined instruction parser
bool is_ident(const std::string& s) {
    if (s.empty() || !(std::isalpha(static_cast<unsigned char>(s[0])) || s[0] == '_')) {
        return false;
    }
    for (char c : s) {
        if (!(std::isalnum(static_cast<unsigned char>(c)) || c == '_')) {
            return false;
        }
    }
    return true;
}

// decimal or 0x-hex number
bool parse_number(const std::string& s, uint64_t& out) {
    if (s.empty()) {
        return false;
    }
    if (s.size() > 2 && s[0] == '0' && (s[1] == 'x' || s[1] == 'X')) {
        if (s.size() > 10) return false;
        for (size_t i = 2; i < s.size(); ++i) {
            if (!std::isxdigit(static_cast<unsigned char>(s[i]))) {
                return false;
            }
        }
        out = std::stoull(s.substr(2), nullptr, 16);
        return true;
    }
    return parse_uint(s, 0, 0xFFFFFFFFull, out);
}

bool parse_operand(const std::string& tok, Operand& op) {
    uint64_t n;
    if (parse_number(tok, n)) { op.is_var = false; op.value = clamp_u16(static_cast<int64_t>(n)); return true; }
    if (is_ident(tok))        { op.is_var = true;  op.name = tok; return true; }
    return false;
}

bool parse_address(const std::string& tok, uint32_t& addr) {
    if (tok.size() < 3 || tok[0] != '0' || (tok[1] != 'x' && tok[1] != 'X')) return false;   // must be hex (0x...)
    uint64_t n;
    if (!parse_number(tok, n)) return false;
    addr = static_cast<uint32_t>(n);
    return true;
}

bool parse_instruction(const std::string& raw, Instruction& ins) {
    std::string s = trim(raw);
    if (s.empty()) return false;

    // PRINT("text") or PRINT("text" + var)
    if (s.size() >= 5 && (s.compare(0, 5, "PRINT") == 0 || s.compare(0, 5, "print") == 0)) {
        size_t lp = s.find('('), rp = s.rfind(')');
        if (lp == std::string::npos || rp == std::string::npos || rp < lp) return false;
        if (!trim(s.substr(5, lp - 5)).empty() || !trim(s.substr(rp + 1)).empty()) return false;
        std::string content = trim(s.substr(lp + 1, rp - lp - 1));
        if (content.empty() || content[0] != '"') return false;
        size_t q = content.find('"', 1);
        if (q == std::string::npos) return false;
        ins.type = InsType::PRINT;
        ins.msg = content.substr(1, q - 1);
        std::string rest = trim(content.substr(q + 1));
        if (!rest.empty()) {
            if (rest[0] != '+') return false;
            std::string v = trim(rest.substr(1));
            if (!is_ident(v)) return false;
            ins.print_var = v;
        }
        return true;
    }

    std::string norm = s;
    for (char& ch : norm) if (ch == '(' || ch == ')' || ch == ',') ch = ' ';
    std::istringstream is(norm);
    std::vector<std::string> t;
    for (std::string w; is >> w;) t.push_back(w);
    std::string op = t[0];
    for (auto& ch : op) ch = static_cast<char>(std::toupper(static_cast<unsigned char>(ch)));

    if (op == "DECLARE" && t.size() == 3) {
        if (!is_ident(t[1]) || !parse_operand(t[2], ins.a)) return false;
        ins.type = InsType::DECLARE; ins.var = t[1];
        return true;
    }
    if ((op == "ADD" || op == "SUBTRACT") && t.size() == 4) {
        if (!is_ident(t[1]) || !parse_operand(t[2], ins.a) || !parse_operand(t[3], ins.b)) return false;
        ins.type = (op == "ADD") ? InsType::ADD : InsType::SUBTRACT; ins.var = t[1];
        return true;
    }
    if (op == "SLEEP" && t.size() == 2) {
        uint64_t n;
        if (!parse_uint(t[1], 0, 255, n)) return false;
        ins.type = InsType::SLEEP; ins.sleep = static_cast<uint8_t>(n);
        return true;
    }
    if (op == "READ" && t.size() == 3) {                 // READ var 0xADDR
        if (!is_ident(t[1]) || !parse_address(t[2], ins.addr)) return false;
        ins.type = InsType::READ; ins.var = t[1];
        return true;
    }
    if (op == "WRITE" && t.size() == 3) {                // WRITE 0xADDR value|var
        if (!parse_address(t[1], ins.addr) || !parse_operand(t[2], ins.a)) return false;
        ins.type = InsType::WRITE;
        return true;
    }
    return false;
}

// parse to valid instruction list (or return false if invalid). Handles unescaping and splitting by semicolons.
bool parse_program(const std::string& text, std::vector<Instruction>& out) {
    out.clear();

    std::string t = trim(text);

    // Program must be enclosed in double quotes
    if (t.size() < 2 || t.front() != '"' || t.back() != '"') {
        return false;
    }

    t = t.substr(1, t.size() - 2);

    // Unescape \" into "
    std::string un;

    for (size_t i = 0; i < t.size(); ++i) {
        if (t[i] == '\\' && i + 1 < t.size() && t[i + 1] == '"') {
            un += '"';
            ++i;
        } else {
            un += t[i];
        }
    }

    // Split instructions using semicolons.
    // Ignore semicolons inside PRINT strings.
    std::vector<std::string> parts;
    std::string cur;
    bool inq = false;

    for (char ch : un) {
        if (ch == '"') {
            inq = !inq;
        }

        if (ch == ';' && !inq) {
            parts.push_back(cur);
            cur.clear();
        } else {
            cur += ch;
        }
    }

    // Reject unmatched quotation marks
    if (inq) {
        return false;
    }

    parts.push_back(cur);

    std::vector<Instruction> parsed;

    for (const auto& p : parts) {
        if (trim(p).empty()) {
            continue;
        }

        Instruction ins;

        if (!parse_instruction(p, ins)) {
            return false;
        }

        parsed.push_back(std::move(ins));
    }

    // MO2 requirement: 1 to 50 instructions
    if (parsed.size() < SCREEN_C_MIN_INS ||
        parsed.size() > SCREEN_C_MAX_INS) {
        return false;
    }

    out = std::move(parsed);

    return true;
}


// Moves the process stack forward to the next instruction, returning true if there is a next instruction, false if the process has finished.
bool advance(Process& proc) {
    while (!proc.stack.empty()) {
        Frame& f = proc.stack.back();
        if (f.id >= f.body->size()) {
            if (--f.remaining > 0) f.id = 0; // next loop iteration
            else proc.stack.pop_back();
            continue;
        }
        const Instruction& ins = (*f.body)[f.id];
        if (ins.type == InsType::FOR) {
            f.id++;
            if (ins.repeats > 0 && !ins.body.empty())
                proc.stack.push_back(Frame{&ins.body, 0, ins.repeats}); // may invalidate f
            continue;
        }
        return true;
    }
    return false;
}

// next instruction without executing it (nullptr if finished)
const Instruction* peek_instruction(Process& proc) {
    if (!advance(proc)) return nullptr;
    Frame& f = proc.stack.back();
    return &(*f.body)[f.id];
}

// Works out which pages `ins` needs and validates READ/WRITE addresses.
bool plan_access(const Process& p, const Instruction& ins, std::vector<uint32_t>& need, uint32_t& bad_addr) {
    bool sym = false;
    switch (ins.type) {
        case InsType::PRINT:    sym = !ins.print_var.empty(); break;
        case InsType::DECLARE:  sym = true; break;
        case InsType::ADD:
        case InsType::SUBTRACT: sym = true; break;
        case InsType::READ:     sym = true; break;
        case InsType::WRITE:    sym = ins.a.is_var; break;
        default: break;
    }
    if (sym) need.push_back(0);   // symbol table lives in page 0

    if (ins.type == InsType::READ || ins.type == InsType::WRITE) {
        // The symbol table occupies the first 64 bytes.
        // User READ/WRITE operations must stay within the process's memory.
        const uint64_t access_end = static_cast<uint64_t>(ins.addr) + sizeof(uint16_t);

        if (access_end > p.mem_size) {
            bad_addr = ins.addr;
            return false;
        }

        // Verify that the calculated pages are valid.
        uint32_t p1 = ins.addr / g_mem.frame_size;
        uint32_t p2 = (ins.addr + 1) / g_mem.frame_size;

        if (p1 >= p.pages.size() || p2 >= p.pages.size()) {
            bad_addr = ins.addr;
            return false;
        }

        if (std::find(need.begin(), need.end(), p1) == need.end()) {
            need.push_back(p1);
        }

        if (std::find(need.begin(), need.end(), p2) == need.end()) {
            need.push_back(p2);
        }
    }
    return true;
}

// Executes the next instruction. All needed pages are guaranteed resident when this is called.
bool step_process(Process& proc, int core, uint64_t now_tick) {
    if (!advance(proc)) return false;
    Frame& f = proc.stack.back();
    const Instruction& ins = (*f.body)[f.id++];
    switch (ins.type) {
        case InsType::PRINT: {
            std::string msg = ins.msg;
            if (!ins.print_var.empty()) msg += std::to_string(var_get(proc, ins.print_var));
            proc.logs.push_back({get_current_timestamp(), core, msg});
            break;
        }
        case InsType::DECLARE:
            var_set(proc, ins.var, operand_value(proc, ins.a));
            break;
        case InsType::ADD:
            var_set(proc, ins.var, clamp_u16(int64_t(operand_value(proc, ins.a)) + operand_value(proc, ins.b)));
            break;
        case InsType::SUBTRACT:
            var_set(proc, ins.var, clamp_u16(int64_t(operand_value(proc, ins.a)) - operand_value(proc, ins.b)));
            break;
        case InsType::READ:
            var_set(proc, ins.var, read_u16(proc, ins.addr));
            break;
        case InsType::WRITE:
            write_u16(proc, ins.addr, operand_value(proc, ins.a));
            break;
        case InsType::SLEEP:
            proc.state = State::SLEEPING;
            proc.wake_tick = now_tick + ins.sleep;
            break;
        default: break;
    }
    proc.pc = ins.line;
    return true;
}

constexpr int TICK_MS = 10;

struct Core {
    ProcPtr proc;
    ProcPtr last;
    uint32_t delay_left = 0;
    bool busy = false;
};

// Scheduler
std::atomic<uint64_t> g_cpu_ticks{0};

struct Scheduler {
    std::mutex m;// guards everything below (and g_mem)
    std::vector<Core> cores;
    std::queue<ProcPtr> ready;
    std::vector<ProcPtr> sleeping;
    std::vector<ProcPtr> finished;
    std::vector<ProcPtr> all_procs; // every process ever created (for process-smi / vmstat)
    std::unordered_map<std::string, ProcPtr>  by_name; // newest process per name

    uint64_t idle_ticks = 0, active_ticks = 0; // per-core CPU tick counters (vmstat)

    std::atomic<bool> running{false};
    std::thread tick_thread;
    std::vector<std::thread> workers;
    std::condition_variable  cv;
    int next_auto_name = 1;

    std::string next_name() {   // caller holds m
        while (true) {
            std::ostringstream os;
            os << "p" << std::setw(2) << std::setfill('0') << next_auto_name++;
            auto it = by_name.find(os.str());
            if (it == by_name.end() || it->second->state == State::FINISHED) return os.str();
        }
    }

    void add_process_locked(const ProcPtr& p) {   // caller holds m
        by_name[p->name] = p;
        all_procs.push_back(p);
        g_mem.register_proc(p.get());
        ready.push(p);
    }

    ProcPtr create_process(const std::string& name, uint32_t mem_size, std::vector<Instruction>* program = nullptr) {
        std::lock_guard<std::mutex> lock(m);
        auto it = by_name.find(name);
        if (it != by_name.end() && it->second->state != State::FINISHED) return nullptr;
        ProcPtr p;
        if (program) {
            p = make_process_shell(name, mem_size);
            p->instructions = std::move(*program);
            finalize_process(p);
        } else {
            p = generate_dummy_process(name, mem_size);
        }
        add_process_locked(p);
        return p;
    }

    void wake_sleepers(uint64_t now) {   // caller holds m
        for (size_t i = 0; i < sleeping.size();) {
            if (now >= sleeping[i]->wake_tick) {
                sleeping[i]->state = State::READY;
                ready.push(sleeping[i]);
                sleeping.erase(sleeping.begin() + i);
            } else ++i;
        }
    }

    // take the process off the core for good (finished or killed by a violation)
    void retire(Core& c, bool violated, uint32_t bad_addr) {   // caller holds m
        Process& p = *c.proc;
        p.pc       = violated ? p.pc : p.line_count;
        p.state    = State::FINISHED;
        p.end_time = get_current_timestamp();
        p.core     = -1;
        if (violated) {
            p.violated       = true;
            p.violation_time = get_hms();
            p.violation_addr = bad_addr;
        }
        g_mem.release(p);
        finished.push_back(c.proc);
        c.proc.reset();
    }

    // One CPU cycle on core ci (FCFS / RR, delay-per-exec, paging, state transitions). Caller holds m.
    void core_cycle(size_t ci, uint64_t now) {
        const bool rr = (g_config.scheduler == "rr");
        Core& c = cores[ci];

        if (!c.proc) {
            if (ready.empty()) {
                c.busy = false;
                c.last.reset();
                ++idle_ticks;
                return;
            }
            c.proc = ready.front(); ready.pop();
            c.proc->quantum_used = 0;
            c.delay_left   = 0;
            c.proc->state  = State::RUNNING;
            c.proc->core   = static_cast<int>(ci);
            if (c.proc->start_time.empty()) c.proc->start_time = get_current_timestamp();
        }

        Process& p = *c.proc;
        c.busy = true;
        c.last = c.proc;
        p.quantum_used++;
        ++active_ticks;

        bool violated = false;
        uint32_t bad_addr = 0;

        if (c.delay_left > 0) {
            c.delay_left--;
        } else if (const Instruction* ins = peek_instruction(p)) {
            std::vector<uint32_t> need;
            if (!plan_access(p, *ins, need, bad_addr)) {
                violated = true;
            } else {
                switch (g_mem.ensure_resident(p, need)) {
                    case MemoryManager::Ensure::OK: 
                        step_process(p, static_cast<int>(ci), now);
                        c.delay_left = g_config.delay_per_exec;
                        break;
                    case MemoryManager::Ensure::FAULT:
                        break;
                    case MemoryManager::Ensure::IMPOSSIBLE:
                        violated = true;
                        bad_addr = ins->addr;
                        break;
                }
            }
        }

        if (violated) {
            retire(c, true, bad_addr);
        } else if (!advance(p)) {
            retire(c, false, 0);
        } else if (p.state == State::SLEEPING) {
            p.core = -1;
            sleeping.push_back(c.proc);
            c.proc.reset();
        } else if (rr && p.quantum_used >= g_config.quantum_cycles) { // preempt
            p.state = State::READY;
            p.core  = -1;
            ready.push(c.proc);
            c.proc.reset();
        }
    }

    void core_worker(size_t ci) {
        uint64_t last = 0;
        while (running) {
            {
                std::unique_lock<std::mutex> lock(m);
                cv.wait(lock, [&] { return !running || g_cpu_ticks.load() != last; });
                if (!running) break;
                last = g_cpu_ticks.load();
                core_cycle(ci, last);
            }
        }
    }

    void start() {
        if (running.exchange(true)) return;
        {
            std::lock_guard<std::mutex> lock(m);
            cores.assign(g_config.num_cpu, Core{});
        }
        for (size_t ci = 0; ci < static_cast<size_t>(g_config.num_cpu); ++ci)
            workers.emplace_back([this, ci] { core_worker(ci); });

        // tick thread: advances time, wakes sleepers, generates processes, flushes the backing store
        tick_thread = std::thread([this] {
            uint64_t since_batch = 0;
            while (running) {
                std::this_thread::sleep_for(std::chrono::milliseconds(TICK_MS));
                {
                    std::lock_guard<std::mutex> lock(m);
                    uint64_t now = ++g_cpu_ticks;
                    wake_sleepers(now);
                    if (g_generating && ++since_batch >= g_config.batch_process_freq) {
                        since_batch = 0;
                        add_process_locked(generate_dummy_process(next_name(), random_proc_mem()));
                    }
                    g_mem.flush_backing(false);
                }
                cv.notify_all(); // let every core run this tick
            }
        });
    }

    void stop() {
        if (!running.exchange(false)) return;
        { std::lock_guard<std::mutex> lock(m); } // make sure no worker misses the wake-up
        cv.notify_all();
        if (tick_thread.joinable()) tick_thread.join();
        for (auto& w : workers) if (w.joinable()) w.join();
        workers.clear();
        g_mem.flush_backing(false);
    }
};

Scheduler g_scheduler;

// Commands
void cmd_initialize() {
    if (g_initialized) {
        print_message("\nSystem has already been initialized.");
        return;
    }

    const std::string config_path = "config.txt";
    if (!load_config(config_path, g_config)) {
        print_message("\nError: Failed to open " + config_path + ". Using default configurations.");
    }

    g_mem.init(g_config.max_overall_mem, g_config.mem_per_frame);
    g_scheduler.start();
    g_initialized = true;

    print_message("\nSystem initialized successfully.");
    print_message("Cores: " + std::to_string(g_config.num_cpu) +
                  " | Scheduler: " + g_config.scheduler +
                  " | Quantum: " + std::to_string(g_config.quantum_cycles));
    print_message("Memory: " + std::to_string(g_config.max_overall_mem) + " bytes | Frame size: " +
                  std::to_string(g_config.mem_per_frame) + " bytes | Frames: " + std::to_string(g_mem.num_frames));
}

void cmd_scheduler_start() {
    if (g_generating.exchange(true)) {
        print_message("Scheduler is already generating processes.");
        return;
    }
    print_message("Scheduler started: generating a process every " +
                  std::to_string(g_config.batch_process_freq) + " CPU tick(s).");
}

void cmd_scheduler_stop() {
    if (!g_generating.exchange(false)) {
        print_message("Scheduler is not generating processes.");
        return;
    }
    print_message("Scheduler stopped.");
}

std::string build_status_report(); // defined below

void cmd_report_util() {
    std::ofstream out("csopesy-log.txt");
    if (!out) { print_message("Error: could not write csopesy-log.txt"); return; }
    out << build_status_report() << "\n";
    out.close();
    print_message("Report generated at " +
        std::filesystem::absolute("csopesy-log.txt").string() + "!");
}

// number of cores that executed something during the most recent tick (caller holds scheduler.m)
size_t busy_cores_locked() {
    size_t used = 0;
    for (const auto& c : g_scheduler.cores) if (c.busy) ++used;
    return used;
}

// screen -ls, shows running and finished processes, their core, PC, and line count
std::string build_status_report() {
    std::lock_guard<std::mutex> lock(g_scheduler.m);

    // A core counts as "used" if it executed a process during the most recent tick.
    struct Row { ProcPtr p; int core; };
    std::vector<Row> listed;
    std::unordered_set<const Process*> seen;
    size_t used = 0;

    for (size_t ci = 0; ci < g_scheduler.cores.size(); ++ci) {
        const Core& c = g_scheduler.cores[ci];
        if (!c.busy) continue;
        ++used;
        if (c.last && c.last->state != State::FINISHED && seen.insert(c.last.get()).second)
            listed.push_back({c.last, static_cast<int>(ci)});
    }
    // sleeping processes are mid-run but off the CPU, so list them too (core shown as "-")
    for (const auto& p : g_scheduler.sleeping)
        if (seen.insert(p.get()).second) listed.push_back({p, -1});

    const size_t total_cores = g_scheduler.cores.size();
    const size_t utilization = total_cores ? (used * 100) / total_cores : 0;

    size_t name_w = 10;
    for (const auto& r : listed)               name_w = std::max(name_w, r.p->name.size());
    for (const auto& p : g_scheduler.finished) name_w = std::max(name_w, p->name.size());
    name_w += 3;

    std::ostringstream os;
    os << "CPU utilization: " << utilization << "%\n"
       << "Cores used: " << used << "\n"
       << "Cores available: " << (total_cores - used) << "\n\n"
       << "--------------------------------------\n"
       << "Running processes:\n";
    for (const auto& r : listed) {
        os << std::left << std::setw(static_cast<int>(name_w)) << r.p->name
           << r.p->start_time << "    Core: " << std::setw(6)
           << (r.core >= 0 ? std::to_string(r.core) : std::string("-"))
           << r.p->pc << " / " << r.p->line_count << "\n";
    }
    os << "\nFinished processes:\n";
    for (const auto& p : g_scheduler.finished) {
        os << std::left << std::setw(static_cast<int>(name_w)) << p->name
           << p->start_time << "    ";
        if (p->violated)
            os << std::setw(12) << "Terminated" << p->pc << " / " << p->line_count
               << "  (access violation at " << to_hex(p->violation_addr) << ")\n";
        else
            os << std::setw(12) << "Finished" << p->line_count << " / " << p->line_count << "\n";
    }
    os << "--------------------------------------";
    return os.str();
}

void cmd_screen_ls() {
    print_message(build_status_report());
}

// summarized view of CPU + memory + per-process memory
void cmd_process_smi() {
    std::ostringstream os;
    {
        std::lock_guard<std::mutex> lock(g_scheduler.m);
        const size_t total_cores = g_scheduler.cores.size();
        const size_t cpu_util = total_cores ? (busy_cores_locked() * 100) / total_cores : 0;
        const uint32_t used_b  = g_mem.used_frames() * g_mem.frame_size;
        const uint32_t total_b = g_mem.total_bytes();
        const uint32_t mem_util = total_b ? (used_b * 100) / total_b : 0;

        os << "\n--------------------------------------------\n"
           << "| PROCESS-SMI V01.00 Driver Version: 01.00 |\n"
           << "--------------------------------------------\n"
           << "CPU-Util: " << cpu_util << "%\n"
           << "Memory Usage: " << used_b << "B / " << total_b << "B\n"
           << "Memory Util: " << mem_util << "%\n\n"
           << "============================================\n"
           << "Running processes and memory usage:\n"
           << "--------------------------------------------\n";
        size_t listed = 0;
        for (const auto& p : g_scheduler.all_procs) {
            if (p->state == State::FINISHED) continue;
            os << std::left << std::setw(14) << p->name
               << std::right << std::setw(7) << (g_mem.resident_pages(*p) * g_mem.frame_size) << "B resident / "
               << p->mem_size << "B allocated\n";
            ++listed;
        }
        if (!listed) os << "(none)\n";
        os << "--------------------------------------------";
    }
    print_message(os.str());
}

// "vmstat": detailed memory / CPU tick / paging counters. "vmstat -f" also prints the frame table.
void cmd_vmstat(std::string_view args) {
    // check for invalid arguments
    if (!args.empty() && args != "-f") {
        print_message("invalid command");
        return;
    }

    std::ostringstream os;
    {
        std::lock_guard<std::mutex> lock(g_scheduler.m);
        const uint32_t used_f  = g_mem.used_frames();
        const uint32_t used_b  = used_f * g_mem.frame_size;
        const uint32_t total_b = g_mem.total_bytes();

        size_t unfinished = 0, finished_n = 0, violated_n = 0;
        for (const auto& p : g_scheduler.all_procs) {
            if (p->state == State::FINISHED) { ++finished_n; if (p->violated) ++violated_n; }
            else ++unfinished;
        }
        const size_t active = std::min(busy_cores_locked(), unfinished);
        const size_t inactive = unfinished - active;

        auto row = [&](uint64_t v, const char* label) {
            os << std::right << std::setw(12) << v << "  " << label << "\n";
        };
        os << "\n";
        row(total_b,                     "bytes total memory");
        row(used_b,                      "bytes used memory");
        row(total_b - used_b,            "bytes free memory");
        row(g_mem.num_frames,            "total frames");
        row(used_f,                      "used frames");
        row(g_mem.num_frames - used_f,   "free frames");
        row(g_mem.frame_size,            "bytes per frame / page");
        row(active,                      "active processes (on a CPU core)");
        row(inactive,                    "inactive processes (ready / sleeping)");
        row(finished_n,                  "finished processes");
        row(violated_n,                  "  of which killed by access violation");
        row(g_scheduler.idle_ticks,      "idle cpu ticks");
        row(g_scheduler.active_ticks,    "active cpu ticks");
        row(g_scheduler.idle_ticks + g_scheduler.active_ticks, "total cpu ticks");
        row(g_mem.paged_in,              "pages paged in");
        row(g_mem.paged_out,             "pages paged out");
        row(g_mem.backing.size(),        "pages currently in backing store");

        if (args == "-f") {
            os << "\nFrame table (frame : pid page):\n";
            for (uint32_t i = 0; i < g_mem.num_frames; ++i) {
                const FrameInfo& f = g_mem.frames[i];
                os << std::setw(5) << i << " : ";
                if (f.pid < 0) os << "free\n";
                else os << "pid " << f.pid << " page " << f.page << "\n";
            }
        }
    }
    print_message(os.str());
}

// process screen attached to a real process (used by screen -s / -c / -r)
void render_process_info(const ProcPtr& proc) {
    std::ostringstream os;
    {
        // workers change logs/pc/state under the scheduler lock, so read them under it too
        std::lock_guard<std::mutex> lock(g_scheduler.m);
        os << "\nProcess name: " << proc->name << "\n"
           << "ID: " << proc->id << "\n"
           << "Memory: " << proc->mem_size << " bytes (" << proc->pages.size() << " pages, "
           << g_mem.resident_pages(*proc) << " resident)\n"
           << "Logs:\n";
        for (const auto& log : proc->logs) {
            os << log.timestamp << " Core:" << log.core << " \"" << log.msg << "\"\n";
        }
        if (proc->violated) {
            os << "\nProcess " << proc->name << " shut down due to memory access violation error that occurred at "
               << proc->violation_time << ". " << to_hex(proc->violation_addr) << " invalid.\n";
        } else if (proc->state == State::FINISHED) {
            os << "\nFinished!\n";
        } else {
            os << "\nCurrent instruction line: " << proc->pc << "\n"
               << "Lines of code: " << proc->line_count << "\n";
        }
    }
    std::lock_guard<std::mutex> lock(console_mutex);
    std::cout << os.str() << std::flush;
}

void process_screen(const ProcPtr& proc) {
    clear_screen();
    render_process_info(proc);

    std::string line;
    while (true) {
        { std::lock_guard<std::mutex> lock(console_mutex); std::cout << "\nroot:\\> " << std::flush; }
        if (!std::getline(std::cin, line)) return;

        if (line == "process-smi") {
            render_process_info(proc);
        }
        else if (line == "exit") {
            clear_screen();
            print_banner();
            print_welcome();
            return;
        }
        else if (!line.empty()) {
            print_message("Invalid command. Use 'process-smi' or 'exit'.");
        }
    }
}

// lists processes, creates a new process, or reopens an existing process screen
void cmd_screen(std::string_view args) {
    std::istringstream iss{std::string(args)};
    std::string flag, name;

    iss >> flag >> name;

    if (flag == "-ls") {
        std::string extra;

        if (iss >> extra) {
            print_message("invalid command");
            return;
        }

        cmd_screen_ls();
    }

    // Create a process with a specified memory allocation
    else if (flag == "-s" && !name.empty()) {
        std::string size_s;
        std::string extra;

        if (!(iss >> size_s) || (iss >> extra)) {
            print_message("invalid command");
            return;
        }

        uint64_t mem = 0;

        if (!parse_mem_pow2(size_s, mem)) {
            print_message("invalid memory allocation");
            return;
        }

        ProcPtr proc = g_scheduler.create_process(
            name, static_cast<uint32_t>(mem)
        );

        if (!proc) {
            print_message("Process " + name + " already exists.");
        } else {
            process_screen(proc);
        }
    }

    // Create a process with user-defined instructions
    else if (flag == "-c" && !name.empty()) {
        std::string size_s;

        if (!(iss >> size_s)) {
            print_message("invalid command");
            return;
        }

        uint64_t mem = 0;

        if (!parse_mem_pow2(size_s, mem)) {
            print_message("invalid memory allocation");
            return;
        }

        std::string rest;
        std::getline(iss, rest);

        std::vector<Instruction> prog;

        if (!parse_program(rest, prog)) {
            print_message("invalid command");
            return;
        }

        ProcPtr proc = g_scheduler.create_process(
            name, static_cast<uint32_t>(mem), &prog
        );

        if (!proc) {
            print_message("Process " + name + " already exists.");
        } else {
            process_screen(proc);
        }
    }

    // Reopen an existing process screen
    else if (flag == "-r" && !name.empty()) {
        ProcPtr proc;
        bool violated = false;

        std::string vtime;
        uint32_t vaddr = 0;

        {
            std::lock_guard<std::mutex> lock(g_scheduler.m);

            auto it = g_scheduler.by_name.find(name);

            if (it != g_scheduler.by_name.end()) {
                if (it->second->state != State::FINISHED) {
                    proc = it->second;
                } else if (it->second->violated) {
                    violated = true;
                    vtime = it->second->violation_time;
                    vaddr = it->second->violation_addr;
                }
            }
        }

        if (violated) {
            print_message(
                "Process " + name +
                " shut down due to memory access violation error that occurred at " +
                vtime + ". " + to_hex(vaddr) + " invalid."
            );
        }
        else if (!proc) {
            print_message("Process " + name + " not found.");
        }
        else {
            process_screen(proc);
        }
    }

    else {
        print_message("invalid command");
    }
}



int main() {
#ifdef _WIN32
    enable_ansi();
#endif
    clear_screen();
    print_banner();
    print_welcome();

    bool running = true;
    std::string line;
    line.reserve(128);

    while (running) {
        {
            std::lock_guard<std::mutex> lock(console_mutex);
            std::cout << "\nroot:\\> " << std::flush;
        }
        if (!std::getline(std::cin, line)) break;

        std::string_view sv(line);
        size_t start = sv.find_first_not_of(" \t\r");
        if (start == std::string_view::npos) continue;
        sv.remove_prefix(start);

        size_t cmd_end = sv.find_first_of(" \t");
        std::string_view cmd = sv.substr(0, cmd_end);

        std::string_view args;
        if (cmd_end != std::string_view::npos) {
            size_t a = sv.find_first_not_of(" \t", cmd_end);
            if (a != std::string_view::npos) args = sv.substr(a);
        }

        if (cmd == "exit") {
            g_generating = false;
            g_scheduler.stop();
            print_message("Terminating console...");
            running = false;
        }
        else if (cmd == "initialize") {
            cmd_initialize();
        }
        else {
            // must initialize before other commands
            if (!g_initialized) {
                print_message("System not initialized. Please run 'initialize' first.");
                continue;
            }

            if (cmd == "screen") {
                cmd_screen(args);
            }
            else if (cmd == "scheduler-start" || cmd == "scheduler-test") {
                cmd_scheduler_start();
            }
            else if (cmd == "scheduler-stop") {
                cmd_scheduler_stop();
            }
            else if (cmd == "report-util") {
                cmd_report_util();
            }
            else if (cmd == "process-smi") {
                cmd_process_smi();
            }
            else if (cmd == "vmstat") {
                cmd_vmstat(args);
            }
            else if (cmd == "clear" || cmd == "cls") {
                clear_screen();
                print_banner();
                print_welcome();
            }
            else {
                print_message("Unknown command.");
            }
        }
    }
    g_generating = false;
    g_scheduler.stop();
    return 0;
}
