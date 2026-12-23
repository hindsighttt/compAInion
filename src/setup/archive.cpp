#include "archive.hpp"

#include "failure.hpp"

#include <algorithm>
#include <atomic>
#include <cstring>
#include <exception>
#include <mutex>
#include <set>
#include <span>
#include <thread>

#define WIN32_LEAN_AND_MEAN
#define NOMINMAX
#include <windows.h>
#include "wide_text.hpp"
#include <bcrypt.h>
#include <compressapi.h>

namespace setup {
namespace fs = std::filesystem;
namespace {

constexpr char magic[8]{'C', 'M', 'P', 'S', 'E', 'T', 'U', 'P'};
constexpr std::size_t hashSize = 32;

struct File {
    HANDLE handle = INVALID_HANDLE_VALUE;
    fs::path path;
    File(const fs::path& file, DWORD access, DWORD share, DWORD create, DWORD flags = FILE_ATTRIBUTE_NORMAL)
        : handle(CreateFileW(file.c_str(), access, share, nullptr, create, flags, nullptr)), path(file) {
        if (handle == INVALID_HANDLE_VALUE) throw Failure(GetLastError(), file);
    }
    ~File() { if (handle != INVALID_HANDLE_VALUE) CloseHandle(handle); }
    File(const File&) = delete;
    File& operator=(const File&) = delete;
    [[nodiscard]] std::uint64_t size() const {
        LARGE_INTEGER value{};
        if (!GetFileSizeEx(handle, &value)) throw Failure(GetLastError(), path);
        return static_cast<std::uint64_t>(value.QuadPart);
    }
    [[nodiscard]] std::vector<unsigned char> read(std::uint64_t at, std::size_t count) const {
        std::vector<unsigned char> bytes(count);
        for (std::size_t done = 0; done < count;) {
            OVERLAPPED where{};
            where.Offset = static_cast<DWORD>(at + done);
            where.OffsetHigh = static_cast<DWORD>((at + done) >> 32);
            DWORD got = 0;
            if (!ReadFile(handle, bytes.data() + done, static_cast<DWORD>(std::min<std::size_t>(count - done, 1u << 24)), &got, &where) || !got)
                throw Failure(Failure::Kind::Damaged, path, GetLastError());
            done += got;
        }
        return bytes;
    }
    void write(const void* data, std::size_t count) const {
        for (std::size_t done = 0; done < count;) {
            DWORD wrote = 0;
            if (!WriteFile(handle, static_cast<const char*>(data) + done, static_cast<DWORD>(std::min<std::size_t>(count - done, 1u << 24)), &wrote, nullptr))
                throw Failure(GetLastError(), path);
            done += wrote;
        }
    }
};

struct Reader {
    const std::vector<unsigned char>& bytes;
    std::size_t at = 0;
    void take(void* to, std::size_t count) {
        if (count > bytes.size() - at) throw Failure(Failure::Kind::Damaged);
        std::memcpy(to, bytes.data() + at, count);
        at += count;
    }
    template<class T> T number() { T value{}; take(&value, sizeof(value)); return value; }
    std::string text() { std::string value(number<std::uint16_t>(), '\0'); take(value.data(), value.size()); return value; }
};
struct Writer {
    std::vector<unsigned char> bytes;
    void put(const void* from, std::size_t count) {
        const auto* p = static_cast<const unsigned char*>(from);
        bytes.insert(bytes.end(), p, p + count);
    }
    template<class T> void number(T value) { put(&value, sizeof(value)); }
    void text(const std::string& value) { number(static_cast<std::uint16_t>(value.size())); put(value.data(), value.size()); }
};

struct ProgramLayout {
    std::uint64_t end = 0;
    IMAGE_DATA_DIRECTORY certificate{};
};

// The payload begins after the program sections and ends before any Authenticode certificate.
ProgramLayout programLayout(const File& file) {
    const auto dos = file.read(0, sizeof(IMAGE_DOS_HEADER));
    IMAGE_DOS_HEADER header{};
    std::memcpy(&header, dos.data(), sizeof(header));
    const auto base = static_cast<std::uint64_t>(header.e_lfanew);
    IMAGE_NT_HEADERS64 nt{};
    const auto ntBytes = file.read(base, sizeof(nt));
    std::memcpy(&nt, ntBytes.data(), sizeof(nt));
    const auto sections = file.read(base + offsetof(IMAGE_NT_HEADERS64, OptionalHeader) + nt.FileHeader.SizeOfOptionalHeader,
                                    nt.FileHeader.NumberOfSections * sizeof(IMAGE_SECTION_HEADER));
    ProgramLayout layout;
    if (nt.OptionalHeader.NumberOfRvaAndSizes > IMAGE_DIRECTORY_ENTRY_SECURITY)
        layout.certificate = nt.OptionalHeader.DataDirectory[IMAGE_DIRECTORY_ENTRY_SECURITY];
    for (std::size_t i = 0; i < nt.FileHeader.NumberOfSections; ++i) {
        IMAGE_SECTION_HEADER section{};
        std::memcpy(&section, sections.data() + i * sizeof(section), sizeof(section));
        layout.end = std::max(layout.end, static_cast<std::uint64_t>(section.PointerToRawData) + section.SizeOfRawData);
    }
    return layout;
}

// A packed path must stay inside the folder it is unpacked to.
bool safe(std::string_view path) {
    if (path.empty() || path.front() == '/' || path.find_first_of("\\:") != std::string_view::npos) return false;
    for (std::size_t at = 0; at <= path.size();) {
        const auto end = std::min(path.find('/', at), path.size());
        const auto part = path.substr(at, end - at);
        if (part.empty() || part == "." || part == "..") return false;
        at = end + 1;
    }
    return true;
}

} // namespace

std::vector<unsigned char> sha256(const void* data, std::size_t size) {
    std::vector<unsigned char> hash(hashSize);
    if (BCryptHash(BCRYPT_SHA256_ALG_HANDLE, nullptr, 0, static_cast<PUCHAR>(const_cast<void*>(data)), static_cast<ULONG>(size),
                   hash.data(), static_cast<ULONG>(hash.size())) != 0)
        throw Failure(Failure::Kind::Other);
    return hash;
}

std::string utf8(std::wstring_view text) {
    std::string out(static_cast<std::size_t>(WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), nullptr, 0, nullptr, nullptr)), '\0');
    WideCharToMultiByte(CP_UTF8, 0, text.data(), static_cast<int>(text.size()), out.data(), static_cast<int>(out.size()), nullptr, nullptr);
    return out;
}
fs::path under(const fs::path& folder, std::string_view relative) {
    if (!safe(relative)) throw Failure(Failure::Kind::Damaged);
    auto path = folder / waifu::wide(relative);
    path.make_preferred();
    return path;
}

Archive readArchive(const fs::path& exe) {
    Archive archive;
    archive.file = exe;
    const File file(exe, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    const auto layout = programLayout(file);
    archive.start = layout.end;
    auto length = file.size();
    try {
        const auto [certificateAt, certificateSize] = layout.certificate;
        if (certificateAt || certificateSize) {
            if (certificateAt < archive.start || !certificateSize ||
                static_cast<std::uint64_t>(certificateAt) + certificateSize > length)
                throw Failure(Failure::Kind::Damaged);
            length = certificateAt; // The PE security directory uses a file offset.
        }
        if (length == archive.start) return archive;
        if (length < archive.start + sizeof(magic) + 4 + hashSize) throw Failure(Failure::Kind::Damaged);
        const auto head = file.read(archive.start, sizeof(magic) + 4 + hashSize);
        if (std::memcmp(head.data(), magic, sizeof(magic)) != 0) throw Failure(Failure::Kind::Damaged);
        std::uint32_t tableSize = 0;
        std::memcpy(&tableSize, head.data() + sizeof(magic), 4);
        if (archive.start + head.size() + tableSize > length) throw Failure(Failure::Kind::Damaged);
        const auto table = file.read(archive.start + head.size(), tableSize);
        if (!std::ranges::equal(sha256(table.data(), table.size()), std::span(head).subspan(sizeof(magic) + 4))) throw Failure(Failure::Kind::Damaged);
        Reader in{table};
        const auto data = archive.start + head.size() + tableSize;
        archive.version = in.text();
        archive.size = in.number<std::uint64_t>();
        archive.appSize = in.number<std::uint64_t>();
        archive.blocks.resize(in.number<std::uint32_t>());
        for (auto& block : archive.blocks) {
            block.at = data + in.number<std::uint64_t>();
            block.packed = in.number<std::uint32_t>();
            block.size = in.number<std::uint32_t>();
            block.hash.resize(hashSize);
            in.take(block.hash.data(), hashSize);
            if (block.at + block.packed > length) throw Failure(Failure::Kind::Damaged); // The download stopped early.
        }
        std::vector<PackedFile> files(in.number<std::uint32_t>());
        for (auto& f : files) {
            f.path = in.text();
            f.size = in.number<std::uint64_t>();
            f.modified = in.number<std::uint64_t>();
            f.block = in.number<std::uint32_t>();
            f.offset = in.number<std::uint32_t>();
            if (!safe(f.path) || f.block >= archive.blocks.size() || f.offset + f.size > archive.blocks[f.block].size) throw Failure(Failure::Kind::Damaged);
        }
        archive.files = std::move(files);
    } catch (const Failure&) {
        archive.damaged = true;
    }
    return archive;
}

void unpack(const Archive& archive, const fs::path& target, const std::function<void(std::uint64_t)>& advance) {
    std::set<fs::path> folders;
    for (const auto& f : archive.files) folders.insert(under(target, f.path).parent_path());
    for (const auto& folder : folders) {
        std::error_code error;
        fs::create_directories(folder, error);
        if (error) throw Failure(static_cast<DWORD>(error.value()), folder);
    }
    std::vector<std::vector<const PackedFile*>> contents(archive.blocks.size());
    for (const auto& f : archive.files) contents[f.block].push_back(&f);

    const File source(archive.file, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    std::atomic<std::size_t> next = 0;
    std::atomic<std::uint64_t> done = 0;
    std::atomic<bool> stop = false;
    std::exception_ptr problem;
    std::mutex guard;
    const auto work = [&] {
        try {
            for (std::size_t i = next++; i < archive.blocks.size() && !stop; i = next++) {
                const auto& block = archive.blocks[i];
                std::vector<unsigned char> bytes(block.size);
                {
                    const auto packed = source.read(block.at, block.packed);
                    if (sha256(packed.data(), packed.size()) != block.hash) throw Failure(Failure::Kind::Damaged, archive.file);
                    DECOMPRESSOR_HANDLE unpacker{};
                    if (!CreateDecompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &unpacker)) throw Failure(GetLastError());
                    SIZE_T got = 0;
                    const bool good = Decompress(unpacker, packed.data(), packed.size(), bytes.data(), bytes.size(), &got) && got == bytes.size();
                    CloseDecompressor(unpacker);
                    if (!good) throw Failure(Failure::Kind::Damaged, archive.file);
                }
                for (const auto* f : contents[i]) {
                    const File out(under(target, f->path), GENERIC_WRITE, 0, CREATE_ALWAYS);
                    // Large files in parts, so the progress keeps moving and stopping is quick.
                    constexpr std::size_t part = 4u << 20;
                    std::size_t at = 0;
                    do {
                        if (stop) return;
                        const auto count = std::min<std::size_t>(part, static_cast<std::size_t>(f->size) - at);
                        out.write(bytes.data() + f->offset + at, count);
                        at += count;
                        advance(done += count);
                    } while (at < f->size);
                    const FILETIME modified{static_cast<DWORD>(f->modified), static_cast<DWORD>(f->modified >> 32)};
                    SetFileTime(out.handle, nullptr, nullptr, &modified);
                }
            }
        } catch (...) {
            stop = true;
            const std::lock_guard lock(guard);
            if (!problem) problem = std::current_exception();
        }
    };
    // A block needs its whole size in memory, so a PC that is short of it gets fewer at once.
    MEMORYSTATUSEX memory{sizeof(memory)};
    GlobalMemoryStatusEx(&memory);
    const auto room = static_cast<unsigned>(memory.ullAvailPhys / (400ull << 20));
    const unsigned count = std::clamp(std::min(std::thread::hardware_concurrency(), room), 1u, 4u);
    {
        std::vector<std::jthread> threads;
        for (unsigned i = 1; i < count; ++i) threads.emplace_back(work);
        work();
    }
    if (problem) std::rethrow_exception(problem);
}

void pack(const fs::path& program, const fs::path& folder, const std::string& version, const fs::path& output) {
    struct Entry { PackedFile file; fs::path from; std::string kind; bool runtime; };
    std::vector<Entry> entries;
    for (const auto& item : fs::recursive_directory_iterator(folder)) {
        if (!item.is_regular_file()) continue;
        Entry e;
        e.from = item.path();
        e.file.path = utf8(item.path().lexically_relative(folder).generic_wstring());
        e.file.size = item.file_size();
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if (!GetFileAttributesExW(e.from.c_str(), GetFileExInfoStandard, &info)) throw Failure(GetLastError(), e.from);
        e.file.modified = (static_cast<std::uint64_t>(info.ftLastWriteTime.dwHighDateTime) << 32) | info.ftLastWriteTime.dwLowDateTime;
        e.kind = utf8(e.from.extension().native());
        e.runtime = e.file.path.starts_with("runtime/");
        entries.push_back(std::move(e));
    }
    if (entries.empty()) throw Failure(Failure::Kind::Other, folder);
    // Similar files next to each other pack better, and equal ones almost disappear.
    std::ranges::sort(entries, [](const Entry& a, const Entry& b) {
        return std::tuple(a.runtime, a.kind, a.from.filename().native(), a.file.path) < std::tuple(b.runtime, b.kind, b.from.filename().native(), b.file.path);
    });
    constexpr std::uint64_t blockSize = 32u << 20;
    std::vector<PackedBlock> blocks;
    std::uint64_t total = 0, app = 0;
    bool runtime = false;
    for (auto& e : entries) {
        if (blocks.empty() || e.runtime != runtime || (blocks.back().size && blocks.back().size + e.file.size > blockSize)) blocks.emplace_back();
        runtime = e.runtime;
        e.file.block = static_cast<std::uint32_t>(blocks.size() - 1);
        e.file.offset = blocks.back().size;
        blocks.back().size += static_cast<std::uint32_t>(e.file.size);
        total += e.file.size;
        if (!e.runtime) app += e.file.size;
    }
    std::vector<std::vector<unsigned char>> packed(blocks.size());
    std::atomic<std::size_t> next = 0;
    std::exception_ptr problem;
    std::mutex guard;
    const auto work = [&] {
        try {
            for (std::size_t i = next++; i < blocks.size(); i = next++) {
                std::vector<unsigned char> bytes;
                bytes.reserve(blocks[i].size);
                for (const auto& e : entries) {
                    if (e.file.block != i || !e.file.size) continue;
                    const auto content = File(e.from, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING).read(0, static_cast<std::size_t>(e.file.size));
                    bytes.insert(bytes.end(), content.begin(), content.end());
                }
                COMPRESSOR_HANDLE packer{};
                if (!CreateCompressor(COMPRESS_ALGORITHM_LZMS, nullptr, &packer)) throw Failure(GetLastError());
                DWORD window = 64u << 20;
                SetCompressorInformation(packer, COMPRESS_INFORMATION_CLASS_BLOCK_SIZE, &window, sizeof(window));
                packed[i].resize(bytes.size() + (1u << 20));
                SIZE_T got = 0;
                const bool good = Compress(packer, bytes.data(), bytes.size(), packed[i].data(), packed[i].size(), &got);
                const DWORD error = GetLastError();
                CloseCompressor(packer);
                if (!good) throw Failure(error);
                packed[i].resize(got);
                blocks[i].packed = static_cast<std::uint32_t>(got);
                blocks[i].hash = sha256(packed[i].data(), packed[i].size());
            }
        } catch (...) {
            const std::lock_guard lock(guard);
            problem = std::current_exception();
        }
    };
    {
        std::vector<std::jthread> threads;
        for (unsigned i = 0; i < std::clamp(std::thread::hardware_concurrency() / 2, 1u, 8u); ++i) threads.emplace_back(work);
    }
    if (problem) std::rethrow_exception(problem);

    Writer table;
    table.text(version);
    table.number(total);
    table.number(app);
    table.number(static_cast<std::uint32_t>(blocks.size()));
    std::uint64_t at = 0;
    for (const auto& block : blocks) {
        table.number(at);
        table.number(block.packed);
        table.number(block.size);
        table.put(block.hash.data(), block.hash.size());
        at += block.packed;
    }
    table.number(static_cast<std::uint32_t>(entries.size()));
    for (const auto& e : entries) {
        table.text(e.file.path);
        table.number(e.file.size);
        table.number(e.file.modified);
        table.number(e.file.block);
        table.number(e.file.offset);
    }
    const File stub(program, GENERIC_READ, FILE_SHARE_READ, OPEN_EXISTING);
    const auto layout = programLayout(stub);
    if (layout.certificate.VirtualAddress || layout.certificate.Size)
        throw std::runtime_error("Pack the installer with an unsigned setup program");
    const auto code = stub.read(0, static_cast<std::size_t>(layout.end));
    const auto hash = sha256(table.bytes.data(), table.bytes.size());
    const auto tableSize = static_cast<std::uint32_t>(table.bytes.size());
    const File out(output, GENERIC_WRITE, 0, CREATE_ALWAYS);
    out.write(code.data(), code.size());
    out.write(magic, sizeof(magic));
    out.write(&tableSize, sizeof(tableSize));
    out.write(hash.data(), hash.size());
    out.write(table.bytes.data(), table.bytes.size());
    for (const auto& bytes : packed) out.write(bytes.data(), bytes.size());
}

} // namespace setup
