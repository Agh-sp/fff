#ifndef _WIN32_WINNT
#define _WIN32_WINNT 0x0601
#endif
#define WIN32_LEAN_AND_MEAN
#define NOMINMAX

#include <windows.h>
#include <tlhelp32.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <cwchar>
#include <exception>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <limits>
#include <optional>
#include <set>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <type_traits>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace {

constexpr wchar_t kProcessName[] = L"zula.exe";
constexpr wchar_t kModuleName[] = L"acknex.dll";

constexpr std::uint32_t kOffsetViewMatrix = 0x243F8C;
constexpr std::uint32_t kOffsetEntityList = 0x265E6C;
constexpr std::uint32_t kOffsetEntityNext = 0x4;
constexpr std::uint32_t kOffsetEntityName = 0xC;
constexpr std::uint32_t kOffsetEntityPosition = 0x3DC;

constexpr std::size_t kMaximumEntities = 16384;
constexpr std::size_t kMaximumCharactersToAnalyze = 128;
constexpr std::size_t kCharacterSnapshotSize = 0x1000;
constexpr std::size_t kMaximumStringLength = 512;

using Address = std::uint64_t;

struct Vector3 {
    float x{};
    float y{};
    float z{};
};

struct D3DXMATRIX {
    float m[4][4]{};
};

static_assert(sizeof(Vector3) == 12, "Unexpected Vector3 size");
static_assert(sizeof(D3DXMATRIX) == 64, "Unexpected D3DXMATRIX size");

class UniqueHandle {
public:
    UniqueHandle() noexcept = default;
    explicit UniqueHandle(HANDLE handle) noexcept : handle_(handle) {}

    ~UniqueHandle() {
        reset();
    }

    UniqueHandle(const UniqueHandle&) = delete;
    UniqueHandle& operator=(const UniqueHandle&) = delete;

    UniqueHandle(UniqueHandle&& other) noexcept : handle_(other.release()) {}

    UniqueHandle& operator=(UniqueHandle&& other) noexcept {
        if (this != &other) {
            reset(other.release());
        }
        return *this;
    }

    [[nodiscard]] bool valid() const noexcept {
        return handle_ != nullptr && handle_ != INVALID_HANDLE_VALUE;
    }

    [[nodiscard]] HANDLE get() const noexcept {
        return handle_;
    }

    HANDLE release() noexcept {
        HANDLE result = handle_;
        handle_ = nullptr;
        return result;
    }

    void reset(HANDLE replacement = nullptr) noexcept {
        if (valid()) {
            CloseHandle(handle_);
        }
        handle_ = replacement;
    }

private:
    HANDLE handle_{};
};

class RemoteMemory {
public:
    explicit RemoteMemory(HANDLE process) noexcept : process_(process) {}

    [[nodiscard]] bool readExact(Address address, void* destination, std::size_t size) const noexcept {
        if (destination == nullptr || size == 0 || address == 0 ||
            address > static_cast<Address>(std::numeric_limits<std::uintptr_t>::max())) {
            return false;
        }

        SIZE_T bytesRead = 0;
        const BOOL result = ReadProcessMemory(
            process_,
            reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(address)),
            destination,
            size,
            &bytesRead);
        return result != FALSE && bytesRead == size;
    }

    [[nodiscard]] std::size_t readSome(Address address, void* destination, std::size_t size) const noexcept {
        if (destination == nullptr || size == 0 || address == 0 ||
            address > static_cast<Address>(std::numeric_limits<std::uintptr_t>::max())) {
            return 0;
        }

        SIZE_T bytesRead = 0;
        ReadProcessMemory(
            process_,
            reinterpret_cast<LPCVOID>(static_cast<std::uintptr_t>(address)),
            destination,
            size,
            &bytesRead);
        return static_cast<std::size_t>(bytesRead);
    }

    template <typename T>
    [[nodiscard]] bool read(Address address, T& value) const noexcept {
        static_assert(std::is_trivially_copyable<T>::value, "Remote reads require trivially-copyable types");
        return readExact(address, &value, sizeof(T));
    }

    [[nodiscard]] bool readPointer(Address address, std::uint8_t pointerSize, Address& value) const noexcept {
        value = 0;
        if (pointerSize == 4) {
            std::uint32_t pointer = 0;
            if (!read(address, pointer)) {
                return false;
            }
            value = pointer;
            return true;
        }

        if (pointerSize == 8) {
            std::uint64_t pointer = 0;
            if (!read(address, pointer)) {
                return false;
            }
            value = pointer;
            return true;
        }

        return false;
    }

private:
    HANDLE process_{};
};

struct ModuleInfo {
    Address base{};
    std::uint32_t size{};
    std::wstring path;
};

struct Attachment {
    DWORD processId{};
    UniqueHandle process;
    ModuleInfo module;
};

struct SectionInfo {
    std::string name;
    std::uint32_t rva{};
    std::uint32_t size{};
    std::uint32_t characteristics{};
};

struct PeInfo {
    std::uint8_t pointerSize{4};
    std::vector<SectionInfo> sections;
};

struct EntityRecord {
    Address address{};
    Address next{};
    Address nameAddress{};
    std::string name;
    Vector3 position{};
    bool positionReadable{};
};

struct EntityScanResult {
    Address listAddress{};
    Address head{};
    bool headReadable{};
    bool completed{};
    std::string stopReason;
    std::vector<EntityRecord> entities;
    std::vector<EntityRecord> characters;
};

struct CharacterSnapshot {
    EntityRecord entity;
    std::vector<std::uint8_t> first;
    std::vector<std::uint8_t> second;
};

enum class StorageKind {
    Int32,
    Float32,
    UInt8
};

struct NumericCandidate {
    std::uint32_t offset{};
    StorageKind storage{StorageKind::Int32};
    double score{};
    bool inverted{};
};

struct BoneCandidate {
    std::uint32_t offset{};
    double score{};
    std::string layout;
};

struct LocalPlayerCandidate {
    std::uint32_t rva{};
    Address entityAddress{};
    std::string entityName;
    std::string sectionName;
    std::size_t codeReferences{};
    double score{};
    bool stable{};
    bool adjacentToEntityArray{};
};

struct AutoDetections {
    std::vector<LocalPlayerCandidate> localPlayerCandidates;
    std::optional<LocalPlayerCandidate> localPlayer;

    std::vector<NumericCandidate> healthCandidates;
    std::optional<NumericCandidate> health;

    std::vector<NumericCandidate> teamCandidates;
    std::optional<NumericCandidate> team;

    std::vector<NumericCandidate> aliveCandidates;
    std::optional<NumericCandidate> alive;

    std::vector<BoneCandidate> boneCandidates;
    std::optional<BoneCandidate> bone;
};

[[nodiscard]] std::string formatHex(Address value, unsigned width = 0) {
    if (width == 0) {
        width = value > std::numeric_limits<std::uint32_t>::max() ? 16U : 8U;
    }

    std::ostringstream output;
    output << "0x" << std::uppercase << std::hex << std::setw(static_cast<int>(width))
           << std::setfill('0') << value;
    return output.str();
}

[[nodiscard]] std::string formatOffset(std::uint32_t value) {
    return formatHex(value, 8);
}

[[nodiscard]] std::string storageName(StorageKind storage) {
    switch (storage) {
    case StorageKind::Int32:
        return "int32";
    case StorageKind::Float32:
        return "float";
    case StorageKind::UInt8:
        return "uint8";
    }
    return "unknown";
}

[[nodiscard]] std::string wideToUtf8(const std::wstring& value) {
    if (value.empty()) {
        return {};
    }

    const int required = WideCharToMultiByte(
        CP_UTF8, 0, value.data(), static_cast<int>(value.size()), nullptr, 0, nullptr, nullptr);
    if (required <= 0) {
        return {};
    }

    std::string result(static_cast<std::size_t>(required), '\0');
    WideCharToMultiByte(
        CP_UTF8,
        0,
        value.data(),
        static_cast<int>(value.size()),
        result.data(),
        required,
        nullptr,
        nullptr);
    return result;
}

[[nodiscard]] std::string currentLocalTimestamp() {
    SYSTEMTIME time{};
    GetLocalTime(&time);

    std::ostringstream output;
    output << std::setfill('0') << std::setw(4) << time.wYear << '-'
           << std::setw(2) << time.wMonth << '-' << std::setw(2) << time.wDay << ' '
           << std::setw(2) << time.wHour << ':' << std::setw(2) << time.wMinute << ':'
           << std::setw(2) << time.wSecond;
    return output.str();
}

[[nodiscard]] bool checkedAdd(Address base, Address offset, Address& result) noexcept {
    if (base > std::numeric_limits<Address>::max() - offset) {
        return false;
    }
    result = base + offset;
    return true;
}

[[nodiscard]] bool plausiblePointer(Address value, std::uint8_t pointerSize) noexcept {
    if (value < 0x10000) {
        return false;
    }

    if (pointerSize == 4) {
        return value <= 0xFFFFFFFFULL;
    }

    return value <= 0x00007FFFFFFFFFFFULL;
}

[[nodiscard]] bool finitePosition(const Vector3& position) noexcept {
    constexpr float limit = 100000000.0F;
    return std::isfinite(position.x) && std::isfinite(position.y) && std::isfinite(position.z) &&
           std::fabs(position.x) < limit && std::fabs(position.y) < limit &&
           std::fabs(position.z) < limit;
}

[[nodiscard]] std::string upperAscii(std::string value) {
    for (char& character : value) {
        const unsigned char byte = static_cast<unsigned char>(character);
        if (byte >= 'a' && byte <= 'z') {
            character = static_cast<char>(byte - ('a' - 'A'));
        }
    }
    return value;
}

[[nodiscard]] bool isCharacterName(const std::string& name) {
    const std::string upper = upperAscii(name);
    return upper.find("CHAR_") != std::string::npos || upper.find("FPS_") != std::string::npos;
}

[[nodiscard]] std::optional<DWORD> findProcessId(const wchar_t* processName) {
    UniqueHandle snapshot(CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0));
    if (!snapshot.valid()) {
        return std::nullopt;
    }

    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    if (Process32FirstW(snapshot.get(), &entry) == FALSE) {
        return std::nullopt;
    }

    do {
        if (_wcsicmp(entry.szExeFile, processName) == 0) {
            return entry.th32ProcessID;
        }
    } while (Process32NextW(snapshot.get(), &entry) != FALSE);

    return std::nullopt;
}

[[nodiscard]] std::optional<ModuleInfo> findModule(DWORD processId, const wchar_t* moduleName) {
    for (int attempt = 0; attempt < 8; ++attempt) {
        UniqueHandle snapshot(CreateToolhelp32Snapshot(
            TH32CS_SNAPMODULE | TH32CS_SNAPMODULE32, processId));

        if (!snapshot.valid()) {
            if (GetLastError() == ERROR_BAD_LENGTH) {
                std::this_thread::sleep_for(std::chrono::milliseconds(50));
                continue;
            }
            return std::nullopt;
        }

        MODULEENTRY32W entry{};
        entry.dwSize = sizeof(entry);
        if (Module32FirstW(snapshot.get(), &entry) == FALSE) {
            return std::nullopt;
        }

        do {
            if (_wcsicmp(entry.szModule, moduleName) == 0) {
                ModuleInfo module;
                module.base = static_cast<Address>(
                    reinterpret_cast<std::uintptr_t>(entry.modBaseAddr));
                module.size = entry.modBaseSize;
                module.path = entry.szExePath;
                return module;
            }
        } while (Module32NextW(snapshot.get(), &entry) != FALSE);

        return std::nullopt;
    }

    return std::nullopt;
}

[[nodiscard]] bool processIsAlive(HANDLE process) {
    DWORD exitCode = 0;
    return GetExitCodeProcess(process, &exitCode) != FALSE && exitCode == STILL_ACTIVE;
}

[[nodiscard]] Attachment waitForAttachment() {
    std::cout << "[i] Waiting for zula.exe..." << std::endl;

    DWORD lastOpenError = ERROR_SUCCESS;
    for (;;) {
        const std::optional<DWORD> processId = findProcessId(kProcessName);
        if (!processId.has_value()) {
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }

        constexpr DWORD access = PROCESS_VM_READ | PROCESS_QUERY_LIMITED_INFORMATION;
        UniqueHandle process(OpenProcess(access, FALSE, *processId));
        if (!process.valid()) {
            const DWORD error = GetLastError();
            if (error != lastOpenError) {
                std::cerr << "[-] OpenProcess failed (error " << error << "). Retrying..." << std::endl;
                lastOpenError = error;
            }
            std::this_thread::sleep_for(std::chrono::seconds(1));
            continue;
        }

        std::cout << "[+] Connected to zula.exe (PID " << *processId
                  << ", PROCESS_VM_READ)" << std::endl;
        std::cout << "[i] Waiting for acknex.dll..." << std::endl;

        while (processIsAlive(process.get())) {
            const std::optional<ModuleInfo> module = findModule(*processId, kModuleName);
            if (module.has_value()) {
                std::cout << "[+] acknex.dll base: " << formatHex(module->base)
                          << " | size: " << formatHex(module->size) << std::endl;
                return Attachment{*processId, std::move(process), *module};
            }
            std::this_thread::sleep_for(std::chrono::milliseconds(500));
        }

        std::cout << "[i] zula.exe closed before acknex.dll was available. Waiting again..."
                  << std::endl;
    }
}

[[nodiscard]] std::optional<PeInfo> readPeInfo(
    const RemoteMemory& memory,
    const ModuleInfo& module) {
    IMAGE_DOS_HEADER dos{};
    if (!memory.read(module.base, dos) || dos.e_magic != IMAGE_DOS_SIGNATURE ||
        dos.e_lfanew < static_cast<LONG>(sizeof(IMAGE_DOS_HEADER)) || dos.e_lfanew > 0x100000) {
        return std::nullopt;
    }

    Address ntAddress = 0;
    if (!checkedAdd(module.base, static_cast<std::uint32_t>(dos.e_lfanew), ntAddress)) {
        return std::nullopt;
    }

    DWORD signature = 0;
    if (!memory.read(ntAddress, signature) || signature != IMAGE_NT_SIGNATURE) {
        return std::nullopt;
    }

    IMAGE_FILE_HEADER fileHeader{};
    if (!memory.read(ntAddress + sizeof(DWORD), fileHeader) || fileHeader.NumberOfSections == 0 ||
        fileHeader.NumberOfSections > 96 || fileHeader.SizeOfOptionalHeader < sizeof(WORD) ||
        fileHeader.SizeOfOptionalHeader > 4096) {
        return std::nullopt;
    }

    const Address optionalHeaderAddress = ntAddress + sizeof(DWORD) + sizeof(IMAGE_FILE_HEADER);
    WORD optionalMagic = 0;
    if (!memory.read(optionalHeaderAddress, optionalMagic)) {
        return std::nullopt;
    }

    PeInfo result;
    if (optionalMagic == IMAGE_NT_OPTIONAL_HDR32_MAGIC) {
        result.pointerSize = 4;
    } else if (optionalMagic == IMAGE_NT_OPTIONAL_HDR64_MAGIC) {
        result.pointerSize = 8;
    } else {
        return std::nullopt;
    }

    const Address sectionTable = optionalHeaderAddress + fileHeader.SizeOfOptionalHeader;
    result.sections.reserve(fileHeader.NumberOfSections);

    for (WORD index = 0; index < fileHeader.NumberOfSections; ++index) {
        IMAGE_SECTION_HEADER section{};
        const Address sectionAddress = sectionTable +
            static_cast<Address>(index) * sizeof(IMAGE_SECTION_HEADER);
        if (!memory.read(sectionAddress, section)) {
            return std::nullopt;
        }

        if (section.VirtualAddress >= module.size) {
            continue;
        }

        char name[IMAGE_SIZEOF_SHORT_NAME + 1]{};
        std::memcpy(name, section.Name, IMAGE_SIZEOF_SHORT_NAME);

        const std::uint64_t requestedSize = std::max<std::uint32_t>(
            section.Misc.VirtualSize, section.SizeOfRawData);
        const std::uint64_t availableSize = module.size - section.VirtualAddress;
        const std::uint32_t sectionSize = static_cast<std::uint32_t>(
            std::min<std::uint64_t>(requestedSize, availableSize));
        if (sectionSize == 0) {
            continue;
        }

        result.sections.push_back(SectionInfo{
            name,
            section.VirtualAddress,
            sectionSize,
            section.Characteristics});
    }

    return result;
}

[[nodiscard]] std::optional<std::string> readRemoteCString(
    const RemoteMemory& memory,
    Address address,
    std::uint8_t pointerSize,
    std::size_t maximumLength = kMaximumStringLength) {
    if (!plausiblePointer(address, pointerSize) || maximumLength == 0) {
        return std::nullopt;
    }

    std::string result;
    result.reserve(std::min<std::size_t>(maximumLength, 128));

    std::array<char, 64> block{};
    for (std::size_t offset = 0; offset < maximumLength;) {
        const std::size_t requested = std::min(block.size(), maximumLength - offset);
        const std::size_t bytesRead = memory.readSome(address + offset, block.data(), requested);
        if (bytesRead == 0) {
            return std::nullopt;
        }

        for (std::size_t index = 0; index < bytesRead; ++index) {
            const unsigned char byte = static_cast<unsigned char>(block[index]);
            if (byte == 0) {
                if (result.empty()) {
                    return std::nullopt;
                }
                return result;
            }

            if (byte < 0x20 || byte == 0x7F) {
                return std::nullopt;
            }
            result.push_back(static_cast<char>(byte));
        }

        offset += bytesRead;
        if (bytesRead != requested) {
            return std::nullopt;
        }
    }

    return std::nullopt;
}

[[nodiscard]] EntityScanResult scanEntities(
    const RemoteMemory& memory,
    const ModuleInfo& module,
    std::uint8_t pointerSize) {
    EntityScanResult result;
    result.listAddress = module.base + kOffsetEntityList;

    if (!memory.readPointer(result.listAddress, pointerSize, result.head)) {
        result.stopReason = "EntityList pointer is unreadable";
        return result;
    }

    result.headReadable = true;
    if (result.head == 0) {
        result.completed = true;
        result.stopReason = "EntityList is empty";
        return result;
    }

    std::unordered_set<Address> visited;
    visited.reserve(1024);

    Address current = result.head;
    for (std::size_t count = 0; count < kMaximumEntities; ++count) {
        if (!plausiblePointer(current, pointerSize)) {
            result.stopReason = "invalid entity pointer " + formatHex(current);
            break;
        }

        if (!visited.insert(current).second) {
            result.completed = true;
            result.stopReason = "linked-list cycle reached at " + formatHex(current);
            break;
        }

        EntityRecord entity;
        entity.address = current;

        if (!memory.readPointer(current + kOffsetEntityNext, pointerSize, entity.next)) {
            result.stopReason = "EntityNext is unreadable at " + formatHex(current + kOffsetEntityNext);
            result.entities.push_back(std::move(entity));
            break;
        }

        if (memory.readPointer(current + kOffsetEntityName, pointerSize, entity.nameAddress)) {
            const std::optional<std::string> name = readRemoteCString(
                memory, entity.nameAddress, pointerSize);
            if (name.has_value()) {
                entity.name = *name;
            }
        }

        entity.positionReadable = memory.read(current + kOffsetEntityPosition, entity.position) &&
            finitePosition(entity.position);

        result.entities.push_back(entity);
        if (isCharacterName(entity.name)) {
            result.characters.push_back(entity);
        }

        if (entity.next == 0) {
            result.completed = true;
            result.stopReason = "end of linked list";
            break;
        }
        current = entity.next;
    }

    if (result.entities.size() == kMaximumEntities) {
        result.stopReason = "entity traversal limit reached";
    }

    return result;
}

template <typename Callback>
void forEachSectionChunk(
    const RemoteMemory& memory,
    const ModuleInfo& module,
    const SectionInfo& section,
    Callback&& callback) {
    constexpr std::size_t chunkSize = 64 * 1024;
    std::vector<std::uint8_t> buffer(chunkSize);

    std::uint64_t cursor = 0;
    while (cursor < section.size) {
        const std::size_t requested = static_cast<std::size_t>(
            std::min<std::uint64_t>(chunkSize, section.size - cursor));
        const Address remoteAddress = module.base + section.rva + cursor;
        const std::size_t bytesRead = memory.readSome(remoteAddress, buffer.data(), requested);
        if (bytesRead == requested) {
            callback(remoteAddress, buffer.data(), bytesRead);
        } else {
            constexpr std::size_t pageSize = 4096;
            for (std::size_t pageOffset = 0; pageOffset < requested; pageOffset += pageSize) {
                const std::size_t pageRequest = std::min(pageSize, requested - pageOffset);
                const std::size_t pageBytes = memory.readSome(
                    remoteAddress + pageOffset, buffer.data(), pageRequest);
                if (pageBytes != 0) {
                    callback(remoteAddress + pageOffset, buffer.data(), pageBytes);
                }
            }
        }
        cursor += requested;
    }
}

[[nodiscard]] bool readPointerFromBytes(
    const std::uint8_t* bytes,
    std::size_t available,
    std::size_t offset,
    std::uint8_t pointerSize,
    Address& result) noexcept {
    result = 0;
    if (bytes == nullptr || offset > available || pointerSize > available - offset) {
        return false;
    }

    if (pointerSize == 4) {
        std::uint32_t value = 0;
        std::memcpy(&value, bytes + offset, sizeof(value));
        result = value;
        return true;
    }

    if (pointerSize == 8) {
        std::uint64_t value = 0;
        std::memcpy(&value, bytes + offset, sizeof(value));
        result = value;
        return true;
    }

    return false;
}

[[nodiscard]] std::vector<LocalPlayerCandidate> scanLocalPlayerCandidates(
    const RemoteMemory& memory,
    const ModuleInfo& module,
    const PeInfo& pe,
    const std::vector<EntityRecord>& characters) {
    std::vector<LocalPlayerCandidate> candidates;
    if (characters.empty() || pe.sections.empty()) {
        return candidates;
    }

    std::unordered_map<Address, std::size_t> characterByAddress;
    for (std::size_t index = 0; index < characters.size(); ++index) {
        characterByAddress.emplace(characters[index].address, index);
    }

    std::unordered_set<std::uint32_t> seenRvas;
    for (const SectionInfo& section : pe.sections) {
        const bool writable = (section.characteristics & IMAGE_SCN_MEM_WRITE) != 0;
        const bool readable = (section.characteristics & IMAGE_SCN_MEM_READ) != 0;
        if (!writable || !readable) {
            continue;
        }

        forEachSectionChunk(memory, module, section, [&](
            Address chunkAddress,
            const std::uint8_t* bytes,
            std::size_t bytesRead) {
            for (std::size_t index = 0; index + pe.pointerSize <= bytesRead; ++index) {
                if ((chunkAddress + index) % pe.pointerSize != 0) {
                    continue;
                }

                Address value = 0;
                if (!readPointerFromBytes(bytes, bytesRead, index, pe.pointerSize, value)) {
                    continue;
                }

                const auto character = characterByAddress.find(value);
                if (character == characterByAddress.end()) {
                    continue;
                }

                const Address slotAddress = chunkAddress + index;
                if (slotAddress < module.base || slotAddress - module.base > 0xFFFFFFFFULL) {
                    continue;
                }

                const std::uint32_t rva = static_cast<std::uint32_t>(slotAddress - module.base);
                if (rva == kOffsetEntityList || !seenRvas.insert(rva).second) {
                    continue;
                }

                const EntityRecord& entity = characters[character->second];
                LocalPlayerCandidate candidate;
                candidate.rva = rva;
                candidate.entityAddress = entity.address;
                candidate.entityName = entity.name;
                candidate.sectionName = section.name;
                candidates.push_back(std::move(candidate));
            }
        });
    }

    if (candidates.empty()) {
        return candidates;
    }

    std::unordered_map<Address, std::size_t> candidateBySlot;
    candidateBySlot.reserve(candidates.size());
    for (std::size_t index = 0; index < candidates.size(); ++index) {
        candidateBySlot.emplace(module.base + candidates[index].rva, index);
    }

    for (const SectionInfo& section : pe.sections) {
        const bool executable = (section.characteristics & IMAGE_SCN_MEM_EXECUTE) != 0;
        const bool readable = (section.characteristics & IMAGE_SCN_MEM_READ) != 0;
        if (!executable || !readable) {
            continue;
        }

        forEachSectionChunk(memory, module, section, [&](
            Address,
            const std::uint8_t* bytes,
            std::size_t bytesRead) {
            for (std::size_t index = 0; index + pe.pointerSize <= bytesRead; ++index) {
                Address immediate = 0;
                if (!readPointerFromBytes(bytes, bytesRead, index, pe.pointerSize, immediate)) {
                    continue;
                }

                const auto candidate = candidateBySlot.find(immediate);
                if (candidate != candidateBySlot.end()) {
                    ++candidates[candidate->second].codeReferences;
                }
            }
        });
    }

    std::unordered_set<std::uint32_t> candidateRvas;
    for (const LocalPlayerCandidate& candidate : candidates) {
        candidateRvas.insert(candidate.rva);
    }

    for (LocalPlayerCandidate& candidate : candidates) {
        Address current = 0;
        candidate.stable = memory.readPointer(
            module.base + candidate.rva, pe.pointerSize, current) &&
            current == candidate.entityAddress;

        const std::uint32_t distance = static_cast<std::uint32_t>(pe.pointerSize);
        candidate.adjacentToEntityArray =
            (candidate.rva >= distance && candidateRvas.count(candidate.rva - distance) != 0) ||
            (candidate.rva <= std::numeric_limits<std::uint32_t>::max() - distance &&
             candidateRvas.count(candidate.rva + distance) != 0);

        candidate.score = 28.0;
        candidate.score += static_cast<double>(
            std::min<std::size_t>(candidate.codeReferences, 10)) * 6.0;
        candidate.score += candidate.stable ? 12.0 : -25.0;
        candidate.score += candidate.adjacentToEntityArray ? -18.0 : 8.0;
        if (upperAscii(candidate.sectionName).find("DATA") != std::string::npos) {
            candidate.score += 5.0;
        }
        if (upperAscii(candidate.entityName).find("CHAR_") != std::string::npos) {
            candidate.score += 3.0;
        }
        candidate.score = std::clamp(candidate.score, 0.0, 99.0);
    }

    std::sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
        if (left.codeReferences != right.codeReferences) {
            return left.codeReferences > right.codeReferences;
        }
        if (left.score != right.score) {
            return left.score > right.score;
        }
        return left.rva < right.rva;
    });

    return candidates;
}

[[nodiscard]] std::vector<CharacterSnapshot> captureCharacterSnapshots(
    const RemoteMemory& memory,
    const std::vector<EntityRecord>& characters) {
    constexpr std::size_t minimumSnapshotSize = kOffsetEntityPosition + sizeof(Vector3);
    static constexpr std::array<std::size_t, 7> requestedSizes{
        0x1000, 0xC00, 0xA00, 0x800, 0x600, 0x500, 0x400};

    const auto readSnapshot = [&](Address address) {
        std::vector<std::uint8_t> bytes;
        for (const std::size_t requested : requestedSizes) {
            bytes.assign(requested, 0);
            const std::size_t bytesRead = memory.readSome(address, bytes.data(), bytes.size());
            if (bytesRead >= minimumSnapshotSize) {
                bytes.resize(bytesRead);
                return bytes;
            }
        }
        bytes.clear();
        return bytes;
    };

    std::vector<CharacterSnapshot> snapshots;
    snapshots.reserve(std::min(characters.size(), kMaximumCharactersToAnalyze));

    for (const EntityRecord& entity : characters) {
        if (snapshots.size() == kMaximumCharactersToAnalyze) {
            break;
        }

        CharacterSnapshot snapshot;
        snapshot.entity = entity;
        snapshot.first = readSnapshot(entity.address);
        if (snapshot.first.empty()) {
            continue;
        }
        snapshots.push_back(std::move(snapshot));
    }

    if (snapshots.empty()) {
        return snapshots;
    }

    std::this_thread::sleep_for(std::chrono::milliseconds(300));
    for (CharacterSnapshot& snapshot : snapshots) {
        snapshot.second = readSnapshot(snapshot.entity.address);
    }

    snapshots.erase(
        std::remove_if(snapshots.begin(), snapshots.end(), [](const CharacterSnapshot& snapshot) {
            return snapshot.second.empty();
        }),
        snapshots.end());

    return snapshots;
}

template <typename T>
[[nodiscard]] bool readSnapshotValue(
    const std::vector<std::uint8_t>& bytes,
    std::size_t offset,
    T& value) noexcept {
    static_assert(std::is_trivially_copyable<T>::value, "Snapshot reads require POD values");
    if (offset > bytes.size() || sizeof(T) > bytes.size() - offset) {
        return false;
    }
    std::memcpy(&value, bytes.data() + offset, sizeof(T));
    return true;
}

[[nodiscard]] bool overlapsKnownEntityField(std::size_t offset, std::size_t size) noexcept {
    const auto overlaps = [offset, size](std::size_t fieldOffset, std::size_t fieldSize) {
        return offset < fieldOffset + fieldSize && fieldOffset < offset + size;
    };

    return overlaps(kOffsetEntityNext, sizeof(std::uint32_t)) ||
        overlaps(kOffsetEntityName, sizeof(std::uint32_t)) ||
        overlaps(kOffsetEntityPosition, sizeof(Vector3));
}

[[nodiscard]] double readNumericValue(
    const std::vector<std::uint8_t>& bytes,
    std::uint32_t offset,
    StorageKind storage,
    bool& valid) noexcept {
    valid = false;
    switch (storage) {
    case StorageKind::Int32: {
        std::int32_t value = 0;
        if (readSnapshotValue(bytes, offset, value)) {
            valid = true;
            return static_cast<double>(value);
        }
        break;
    }
    case StorageKind::Float32: {
        float value = 0.0F;
        if (readSnapshotValue(bytes, offset, value) && std::isfinite(value)) {
            valid = true;
            return static_cast<double>(value);
        }
        break;
    }
    case StorageKind::UInt8: {
        std::uint8_t value = 0;
        if (readSnapshotValue(bytes, offset, value)) {
            valid = true;
            return static_cast<double>(value);
        }
        break;
    }
    }
    return 0.0;
}

void sortAndDeduplicateNumeric(std::vector<NumericCandidate>& candidates) {
    std::sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
        if (left.score != right.score) {
            return left.score > right.score;
        }
        if (left.offset != right.offset) {
            return left.offset < right.offset;
        }
        return static_cast<int>(left.storage) < static_cast<int>(right.storage);
    });

    std::unordered_set<std::uint32_t> seen;
    candidates.erase(
        std::remove_if(candidates.begin(), candidates.end(), [&](const NumericCandidate& candidate) {
            return !seen.insert(candidate.offset).second;
        }),
        candidates.end());
}

[[nodiscard]] std::vector<NumericCandidate> detectHealthCandidates(
    const std::vector<CharacterSnapshot>& snapshots) {
    std::vector<NumericCandidate> candidates;
    if (snapshots.size() < 2) {
        return candidates;
    }

    for (std::uint32_t offset = 0; offset + 4 <= kCharacterSnapshotSize; offset += 4) {
        if (overlapsKnownEntityField(offset, 4)) {
            continue;
        }

        for (StorageKind storage : {StorageKind::Int32, StorageKind::Float32}) {
            std::vector<double> firstValues;
            std::vector<double> secondValues;
            bool acceptable = true;

            for (const CharacterSnapshot& snapshot : snapshots) {
                bool firstValid = false;
                bool secondValid = false;
                const double first = readNumericValue(snapshot.first, offset, storage, firstValid);
                const double second = readNumericValue(snapshot.second, offset, storage, secondValid);
                if (!firstValid || !secondValid || first < 0.0 || first > 1000.0 ||
                    second < 0.0 || second > 1000.0) {
                    acceptable = false;
                    break;
                }

                if (storage == StorageKind::Float32 &&
                    (std::fabs(first - std::round(first)) > 0.02 ||
                     std::fabs(second - std::round(second)) > 0.02)) {
                    acceptable = false;
                    break;
                }

                firstValues.push_back(first);
                secondValues.push_back(second);
            }

            if (!acceptable || firstValues.empty()) {
                continue;
            }

            const double maximum = *std::max_element(firstValues.begin(), firstValues.end());
            const double minimum = *std::min_element(firstValues.begin(), firstValues.end());
            if (maximum < 10.0) {
                continue;
            }

            std::size_t nearHundred = 0;
            std::size_t zeroCount = 0;
            std::size_t changedCount = 0;
            std::set<int> uniqueValues;
            for (std::size_t index = 0; index < firstValues.size(); ++index) {
                if (std::fabs(firstValues[index] - 100.0) <= 0.02) {
                    ++nearHundred;
                }
                if (std::fabs(firstValues[index]) <= 0.02) {
                    ++zeroCount;
                }
                if (std::fabs(firstValues[index] - secondValues[index]) > 0.02) {
                    ++changedCount;
                }
                uniqueValues.insert(static_cast<int>(std::lround(firstValues[index])));
            }

            double score = 20.0;
            score += maximum <= 500.0 ? 10.0 : 0.0;
            score += maximum <= 250.0 ? 10.0 : 0.0;
            score += maximum >= 20.0 ? 10.0 : 0.0;
            score += 35.0 * static_cast<double>(nearHundred) /
                static_cast<double>(firstValues.size());
            score += (zeroCount != 0 && zeroCount != firstValues.size()) ? 15.0 : 0.0;
            score += changedCount != 0 ? 10.0 : 5.0;
            score += uniqueValues.size() > 1 ? 5.0 : 0.0;
            if (minimum == maximum && nearHundred == 0) {
                score -= 15.0;
            }
            if (uniqueValues.size() == 1 && changedCount == 0) {
                score = std::min(score, 74.0);
            }

            score = std::clamp(score, 0.0, 99.0);
            if (score >= 55.0) {
                candidates.push_back(NumericCandidate{offset, storage, score, false});
            }
        }
    }

    sortAndDeduplicateNumeric(candidates);
    return candidates;
}

[[nodiscard]] std::vector<NumericCandidate> detectTeamCandidates(
    const std::vector<CharacterSnapshot>& snapshots) {
    std::vector<NumericCandidate> candidates;
    if (snapshots.size() < 2) {
        return candidates;
    }

    for (StorageKind storage : {StorageKind::Int32, StorageKind::UInt8}) {
        const std::uint32_t step = storage == StorageKind::Int32 ? 4U : 1U;
        const std::uint32_t width = storage == StorageKind::Int32 ? 4U : 1U;

        for (std::uint32_t offset = 0; offset + width <= kCharacterSnapshotSize; offset += step) {
            if (overlapsKnownEntityField(offset, width)) {
                continue;
            }

            std::set<int> values;
            std::size_t stableCount = 0;
            bool acceptable = true;
            for (const CharacterSnapshot& snapshot : snapshots) {
                bool firstValid = false;
                bool secondValid = false;
                const double first = readNumericValue(snapshot.first, offset, storage, firstValid);
                const double second = readNumericValue(snapshot.second, offset, storage, secondValid);
                if (!firstValid || !secondValid || first < 0.0 || first > 4.0 ||
                    second < 0.0 || second > 4.0) {
                    acceptable = false;
                    break;
                }

                values.insert(static_cast<int>(first));
                if (first == second) {
                    ++stableCount;
                }
            }

            if (!acceptable || values.size() < 2 || *values.rbegin() < 2) {
                continue;
            }

            const bool exactOneTwo = values.size() == 2 && values.count(1) != 0 && values.count(2) != 0;
            const double stability = static_cast<double>(stableCount) /
                static_cast<double>(snapshots.size());
            if (stability < 0.8) {
                continue;
            }

            double score = exactOneTwo ? 55.0 : 38.0;
            score += stability * 30.0;
            score += storage == StorageKind::Int32 ? 10.0 : 0.0;
            score = std::clamp(score, 0.0, 99.0);
            if (score >= 65.0) {
                candidates.push_back(NumericCandidate{offset, storage, score, false});
            }
        }
    }

    sortAndDeduplicateNumeric(candidates);
    return candidates;
}

[[nodiscard]] std::vector<NumericCandidate> detectAliveCandidates(
    const std::vector<CharacterSnapshot>& snapshots,
    const std::optional<NumericCandidate>& health) {
    std::vector<NumericCandidate> candidates;
    if (snapshots.size() < 2) {
        return candidates;
    }

    for (StorageKind storage : {StorageKind::Int32, StorageKind::UInt8}) {
        const std::uint32_t step = storage == StorageKind::Int32 ? 4U : 1U;
        const std::uint32_t width = storage == StorageKind::Int32 ? 4U : 1U;

        for (std::uint32_t offset = 0; offset + width <= kCharacterSnapshotSize; offset += step) {
            if (overlapsKnownEntityField(offset, width)) {
                continue;
            }

            std::set<int> values;
            std::size_t stableCount = 0;
            std::size_t changedCount = 0;
            std::size_t directMatches = 0;
            std::size_t inverseMatches = 0;
            std::size_t correlationSamples = 0;
            bool acceptable = true;

            for (const CharacterSnapshot& snapshot : snapshots) {
                bool firstValid = false;
                bool secondValid = false;
                const double first = readNumericValue(snapshot.first, offset, storage, firstValid);
                const double second = readNumericValue(snapshot.second, offset, storage, secondValid);
                if (!firstValid || !secondValid || (first != 0.0 && first != 1.0) ||
                    (second != 0.0 && second != 1.0)) {
                    acceptable = false;
                    break;
                }

                values.insert(static_cast<int>(first));
                if (first == second) {
                    ++stableCount;
                } else {
                    ++changedCount;
                }

                if (health.has_value()) {
                    bool healthValid = false;
                    const double healthValue = readNumericValue(
                        snapshot.first, health->offset, health->storage, healthValid);
                    if (healthValid) {
                        const int expectedAlive = healthValue > 0.02 ? 1 : 0;
                        directMatches += static_cast<int>(first) == expectedAlive ? 1U : 0U;
                        inverseMatches += static_cast<int>(first) != expectedAlive ? 1U : 0U;
                        ++correlationSamples;
                    }
                }
            }

            if (!acceptable || values.size() != 2) {
                continue;
            }

            const double stability = static_cast<double>(stableCount) /
                static_cast<double>(snapshots.size());
            double score = 45.0 + stability * 20.0 + (changedCount != 0 ? 10.0 : 0.0);
            bool inverted = false;
            if (correlationSamples != 0) {
                const double direct = static_cast<double>(directMatches) /
                    static_cast<double>(correlationSamples);
                const double inverse = static_cast<double>(inverseMatches) /
                    static_cast<double>(correlationSamples);
                inverted = inverse > direct;
                score += std::max(direct, inverse) * 35.0;
            }
            if (storage == StorageKind::UInt8) {
                score -= 5.0;
            }

            score = std::clamp(score, 0.0, 99.0);
            if (score >= 65.0) {
                candidates.push_back(NumericCandidate{offset, storage, score, inverted});
            }
        }
    }

    sortAndDeduplicateNumeric(candidates);
    return candidates;
}

struct MatrixLayoutScore {
    double score{};
    std::string layout;
};

[[nodiscard]] MatrixLayoutScore evaluateMatrixLayout(
    const std::vector<float>& values,
    std::size_t stride,
    const std::array<std::size_t, 9>& rotationIndices,
    const std::array<std::size_t, 3>& translationIndices,
    const Vector3& entityPosition,
    bool positionReadable,
    std::string layout) {
    constexpr std::size_t matrixCount = 4;
    if (values.size() < stride * matrixCount) {
        return {};
    }

    std::size_t validMatrices = 0;
    std::size_t orthogonalMatrices = 0;
    std::size_t nearEntityMatrices = 0;
    std::vector<Vector3> translations;

    for (std::size_t matrix = 0; matrix < matrixCount; ++matrix) {
        const float* current = values.data() + matrix * stride;
        bool finite = true;
        for (std::size_t index = 0; index < stride; ++index) {
            if (!std::isfinite(current[index]) || std::fabs(current[index]) > 10000000.0F) {
                finite = false;
                break;
            }
        }
        if (!finite) {
            continue;
        }

        const auto rowLengthSquared = [&](std::size_t row) {
            const std::size_t base = row * 3;
            const double x = current[rotationIndices[base]];
            const double y = current[rotationIndices[base + 1]];
            const double z = current[rotationIndices[base + 2]];
            return x * x + y * y + z * z;
        };

        const double row0 = rowLengthSquared(0);
        const double row1 = rowLengthSquared(1);
        const double row2 = rowLengthSquared(2);
        if (row0 < 0.0001 || row1 < 0.0001 || row2 < 0.0001 ||
            row0 > 10000.0 || row1 > 10000.0 || row2 > 10000.0) {
            continue;
        }

        ++validMatrices;

        const auto normalizedDot = [&](std::size_t leftRow, std::size_t rightRow) {
            const std::size_t left = leftRow * 3;
            const std::size_t right = rightRow * 3;
            const double dot =
                static_cast<double>(current[rotationIndices[left]]) * current[rotationIndices[right]] +
                static_cast<double>(current[rotationIndices[left + 1]]) * current[rotationIndices[right + 1]] +
                static_cast<double>(current[rotationIndices[left + 2]]) * current[rotationIndices[right + 2]];
            return std::fabs(dot) /
                std::sqrt(rowLengthSquared(leftRow) * rowLengthSquared(rightRow));
        };

        if (normalizedDot(0, 1) < 0.45 && normalizedDot(0, 2) < 0.45 &&
            normalizedDot(1, 2) < 0.45) {
            ++orthogonalMatrices;
        }

        Vector3 translation{
            current[translationIndices[0]],
            current[translationIndices[1]],
            current[translationIndices[2]]};
        translations.push_back(translation);

        if (positionReadable) {
            const double dx = static_cast<double>(translation.x) - entityPosition.x;
            const double dy = static_cast<double>(translation.y) - entityPosition.y;
            const double dz = static_cast<double>(translation.z) - entityPosition.z;
            if (dx * dx + dy * dy + dz * dz < 50000.0 * 50000.0) {
                ++nearEntityMatrices;
            }
        }
    }

    if (validMatrices < 3) {
        return {};
    }

    bool translationsVary = false;
    for (std::size_t index = 1; index < translations.size(); ++index) {
        const double dx = static_cast<double>(translations[index].x) - translations[0].x;
        const double dy = static_cast<double>(translations[index].y) - translations[0].y;
        const double dz = static_cast<double>(translations[index].z) - translations[0].z;
        if (dx * dx + dy * dy + dz * dz > 0.0001) {
            translationsVary = true;
            break;
        }
    }

    double score = 35.0;
    score += static_cast<double>(validMatrices) / matrixCount * 30.0;
    score += static_cast<double>(orthogonalMatrices) /
        static_cast<double>(validMatrices) * 20.0;
    score += translationsVary ? 10.0 : -15.0;
    if (positionReadable) {
        score += static_cast<double>(nearEntityMatrices) /
            static_cast<double>(validMatrices) * 10.0;
    }

    return MatrixLayoutScore{std::clamp(score, 0.0, 99.0), std::move(layout)};
}

[[nodiscard]] MatrixLayoutScore validateBoneMatrices(
    const RemoteMemory& memory,
    Address address,
    const EntityRecord& entity) {
    constexpr std::size_t floatCount = 4 * 16;
    std::vector<float> values(floatCount);
    const std::size_t bytesRead = memory.readSome(address, values.data(), values.size() * sizeof(float));
    values.resize(bytesRead / sizeof(float));

    static constexpr std::array<std::size_t, 9> rotation3x4{
        0, 1, 2,
        4, 5, 6,
        8, 9, 10};
    static constexpr std::array<std::size_t, 3> translation3x4{3, 7, 11};

    static constexpr std::array<std::size_t, 9> rotation4x4{
        0, 1, 2,
        4, 5, 6,
        8, 9, 10};
    static constexpr std::array<std::size_t, 3> translation4x4Row{12, 13, 14};
    static constexpr std::array<std::size_t, 3> translation4x4Column{3, 7, 11};

    MatrixLayoutScore best = evaluateMatrixLayout(
        values,
        12,
        rotation3x4,
        translation3x4,
        entity.position,
        entity.positionReadable,
        "3x4");

    for (MatrixLayoutScore candidate : {
             evaluateMatrixLayout(
                 values,
                 16,
                 rotation4x4,
                 translation4x4Row,
                 entity.position,
                 entity.positionReadable,
                 "4x4-row-vector"),
             evaluateMatrixLayout(
                 values,
                 16,
                 rotation4x4,
                 translation4x4Column,
                 entity.position,
                 entity.positionReadable,
                 "4x4-column-vector")}) {
        if (candidate.score > best.score) {
            best = std::move(candidate);
        }
    }

    return best;
}

[[nodiscard]] std::vector<BoneCandidate> detectBoneCandidates(
    const RemoteMemory& memory,
    const std::vector<CharacterSnapshot>& snapshots,
    std::uint8_t pointerSize) {
    std::vector<BoneCandidate> candidates;
    if (snapshots.empty()) {
        return candidates;
    }

    for (std::uint32_t offset = 0;
         offset + pointerSize <= kCharacterSnapshotSize;
         offset += pointerSize) {
        if (overlapsKnownEntityField(offset, pointerSize)) {
            continue;
        }

        std::vector<std::pair<Address, const CharacterSnapshot*>> pointers;
        bool stable = true;
        for (const CharacterSnapshot& snapshot : snapshots) {
            Address first = 0;
            Address second = 0;
            if (!readPointerFromBytes(
                    snapshot.first.data(), snapshot.first.size(), offset, pointerSize, first) ||
                !readPointerFromBytes(
                    snapshot.second.data(), snapshot.second.size(), offset, pointerSize, second) ||
                !plausiblePointer(first, pointerSize)) {
                continue;
            }

            if (first != second) {
                stable = false;
                continue;
            }
            pointers.emplace_back(first, &snapshot);
            if (pointers.size() == 4) {
                break;
            }
        }

        const std::size_t required = snapshots.size() == 1 ? 1 : 2;
        if (pointers.size() < required) {
            continue;
        }

        std::unordered_set<Address> distinctPointers;
        std::size_t validated = 0;
        double totalScore = 0.0;
        std::unordered_map<std::string, std::size_t> layouts;
        for (const auto& pointer : pointers) {
            distinctPointers.insert(pointer.first);
            const MatrixLayoutScore validation = validateBoneMatrices(
                memory, pointer.first, pointer.second->entity);
            if (validation.score >= 65.0) {
                ++validated;
                totalScore += validation.score;
                ++layouts[validation.layout];
            }
        }

        if (validated < required) {
            continue;
        }

        auto dominantLayout = std::max_element(
            layouts.begin(), layouts.end(), [](const auto& left, const auto& right) {
                return left.second < right.second;
            });
        if (dominantLayout == layouts.end()) {
            continue;
        }

        double score = totalScore / static_cast<double>(validated);
        score += stable ? 5.0 : 0.0;
        score += distinctPointers.size() > 1 ? 5.0 : 0.0;
        score = std::clamp(score, 0.0, 99.0);
        candidates.push_back(BoneCandidate{offset, score, dominantLayout->first});
    }

    std::sort(candidates.begin(), candidates.end(), [](const auto& left, const auto& right) {
        if (left.score != right.score) {
            return left.score > right.score;
        }
        return left.offset < right.offset;
    });

    return candidates;
}

[[nodiscard]] AutoDetections runAutomaticScans(
    const RemoteMemory& memory,
    const ModuleInfo& module,
    const PeInfo& pe,
    const EntityScanResult& entities) {
    AutoDetections detections;

    detections.localPlayerCandidates = scanLocalPlayerCandidates(
        memory, module, pe, entities.characters);
    if (!detections.localPlayerCandidates.empty()) {
        const LocalPlayerCandidate& first = detections.localPlayerCandidates.front();
        const std::size_t runnerUpReferences = detections.localPlayerCandidates.size() > 1
            ? detections.localPlayerCandidates[1].codeReferences
            : 0;
        const bool accepted = first.stable && first.score >= 60.0 &&
            (detections.localPlayerCandidates.size() == 1 || first.codeReferences >= 2 ||
             (first.codeReferences >= 1 && first.codeReferences > runnerUpReferences));
        if (accepted) {
            detections.localPlayer = first;
        }
    }

    std::vector<EntityRecord> fieldCharacters;
    for (const EntityRecord& entity : entities.characters) {
        if (upperAscii(entity.name).find("CHAR_") != std::string::npos) {
            fieldCharacters.push_back(entity);
        }
    }
    if (fieldCharacters.size() < 2) {
        fieldCharacters = entities.characters;
    }

    const std::vector<CharacterSnapshot> snapshots = captureCharacterSnapshots(
        memory, fieldCharacters);

    detections.healthCandidates = detectHealthCandidates(snapshots);
    if (!detections.healthCandidates.empty() && detections.healthCandidates.front().score >= 78.0) {
        detections.health = detections.healthCandidates.front();
    }

    detections.teamCandidates = detectTeamCandidates(snapshots);
    if (!detections.teamCandidates.empty() && detections.teamCandidates.front().score >= 80.0) {
        detections.team = detections.teamCandidates.front();
    }

    detections.aliveCandidates = detectAliveCandidates(snapshots, detections.health);
    if (!detections.aliveCandidates.empty() && detections.aliveCandidates.front().score >= 82.0) {
        detections.alive = detections.aliveCandidates.front();
    }

    detections.boneCandidates = detectBoneCandidates(memory, snapshots, pe.pointerSize);
    if (!detections.boneCandidates.empty() && detections.boneCandidates.front().score >= 78.0) {
        detections.bone = detections.boneCandidates.front();
    }

    return detections;
}

[[nodiscard]] std::string renderHeader(
    const std::string& timestamp,
    const PeInfo& pe,
    const AutoDetections& detections) {
    std::ostringstream output;
    output << "#ifndef ZULA_OFFSETS_H\n";
    output << "#define ZULA_OFFSETS_H\n\n";
    output << "// Generated by ZulaOffsetDumper at " << timestamp << "\n";
    output << "// Module-relative addresses use acknex.dll as their base.\n\n";

    output << "#define ZULA_ACKNEX_POINTER_SIZE " << static_cast<unsigned>(pe.pointerSize) << "u\n\n";

    output << "#define OFFSET_VIEWMATRIX " << formatOffset(kOffsetViewMatrix) << "u\n";
    output << "#define OFFSET_MATVIEWPROJ OFFSET_VIEWMATRIX\n";
    output << "#define OFFSET_ENTITYLIST " << formatOffset(kOffsetEntityList) << "u\n";
    output << "#define OFFSET_ENTITYNEXT " << formatOffset(kOffsetEntityNext) << "u\n";
    output << "#define OFFSET_ENTITYNAME " << formatOffset(kOffsetEntityName) << "u\n";
    output << "#define OFFSET_ENTITYPOS " << formatOffset(kOffsetEntityPosition) << "u\n\n";

    output << "#define OFFSET_LOCALPLAYER_FOUND " << (detections.localPlayer.has_value() ? 1 : 0) << "\n";
    output << "#define OFFSET_LOCALPLAYER "
           << formatOffset(detections.localPlayer.has_value() ? detections.localPlayer->rva : 0) << "u\n";
    output << "#define OFFSET_LOCAL_PLAYER OFFSET_LOCALPLAYER\n";

    const std::size_t localCandidateCount = std::min<std::size_t>(
        detections.localPlayerCandidates.size(), 16);
    output << "#define OFFSET_LOCALPLAYER_CANDIDATE_COUNT " << localCandidateCount << "u\n";
    for (std::size_t index = 0; index < localCandidateCount; ++index) {
        output << "#define OFFSET_LOCALPLAYER_CANDIDATE_" << index << ' '
               << formatOffset(detections.localPlayerCandidates[index].rva) << "u\n";
    }
    output << '\n';

    output << "#define OFFSET_CHARACTER_HEALTH_FOUND " << (detections.health.has_value() ? 1 : 0) << "\n";
    output << "#define OFFSET_CHARACTER_HEALTH "
           << formatOffset(detections.health.has_value() ? detections.health->offset : 0) << "u\n";
    output << "#define OFFSET_HEALTH OFFSET_CHARACTER_HEALTH\n";
    output << "#define OFFSET_CHARACTER_HEALTH_IS_FLOAT "
           << (detections.health.has_value() && detections.health->storage == StorageKind::Float32 ? 1 : 0)
           << "\n\n";

    output << "#define OFFSET_CHARACTER_TEAM_FOUND " << (detections.team.has_value() ? 1 : 0) << "\n";
    output << "#define OFFSET_CHARACTER_TEAM "
           << formatOffset(detections.team.has_value() ? detections.team->offset : 0) << "u\n";
    output << "#define OFFSET_TEAM OFFSET_CHARACTER_TEAM\n";
    output << "#define OFFSET_CHARACTER_TEAM_IS_BYTE "
           << (detections.team.has_value() && detections.team->storage == StorageKind::UInt8 ? 1 : 0)
           << "\n\n";

    output << "#define OFFSET_CHARACTER_ALIVE_FOUND " << (detections.alive.has_value() ? 1 : 0) << "\n";
    output << "#define OFFSET_CHARACTER_ALIVE "
           << formatOffset(detections.alive.has_value() ? detections.alive->offset : 0) << "u\n";
    output << "#define OFFSET_ALIVE OFFSET_CHARACTER_ALIVE\n";
    output << "#define OFFSET_CHARACTER_ALIVE_IS_BYTE "
           << (detections.alive.has_value() && detections.alive->storage == StorageKind::UInt8 ? 1 : 0)
           << "\n";
    output << "#define OFFSET_CHARACTER_ALIVE_INVERTED "
           << (detections.alive.has_value() && detections.alive->inverted ? 1 : 0) << "\n\n";

    output << "#define OFFSET_CHARACTER_BONEMATRIX_FOUND " << (detections.bone.has_value() ? 1 : 0) << "\n";
    output << "#define OFFSET_CHARACTER_BONEMATRIX "
           << formatOffset(detections.bone.has_value() ? detections.bone->offset : 0) << "u\n";
    output << "#define OFFSET_BONEMATRIX OFFSET_CHARACTER_BONEMATRIX\n";
    output << "#define OFFSET_CHARACTER_BONEMATRIX_LAYOUT_3X4 "
           << (detections.bone.has_value() && detections.bone->layout == "3x4" ? 1 : 0) << "\n";
    output << "#define OFFSET_CHARACTER_BONEMATRIX_LAYOUT_4X4 "
           << (detections.bone.has_value() && detections.bone->layout != "3x4" ? 1 : 0) << "\n\n";

    output << "#endif // ZULA_OFFSETS_H\n";
    return output.str();
}

void writeNumericCandidateList(
    std::ostringstream& output,
    const std::vector<NumericCandidate>& candidates,
    std::size_t maximum = 8) {
    if (candidates.empty()) {
        output << "  none\n";
        return;
    }

    const std::size_t count = std::min(maximum, candidates.size());
    for (std::size_t index = 0; index < count; ++index) {
        const NumericCandidate& candidate = candidates[index];
        output << "  " << (index + 1) << ". +" << formatOffset(candidate.offset)
               << " | " << storageName(candidate.storage)
               << " | confidence " << std::fixed << std::setprecision(1) << candidate.score << "%";
        if (candidate.inverted) {
            output << " | inverted";
        }
        output << '\n';
    }
}

[[nodiscard]] std::string renderTextReport(
    const std::string& timestamp,
    DWORD processId,
    const ModuleInfo& module,
    const PeInfo& pe,
    bool matrixReadable,
    const D3DXMATRIX& matrix,
    const EntityScanResult& entities,
    const AutoDetections& detections) {
    std::ostringstream output;
    output << "Zula Offset Dump\n";
    output << "================\n";
    output << "Generated: " << timestamp << "\n";
    output << "Process: zula.exe\n";
    output << "PID: " << processId << "\n";
    output << "Module: acknex.dll\n";
    output << "Module path: " << wideToUtf8(module.path) << "\n";
    output << "Module base (runtime only): " << formatHex(module.base) << "\n";
    output << "Module size: " << formatHex(module.size) << "\n";
    output << "Target pointer size: " << static_cast<unsigned>(pe.pointerSize) << " bytes\n\n";

    output << "Known offsets\n";
    output << "-------------\n";
    output << "ViewMatrix / matViewProj: acknex.dll + " << formatOffset(kOffsetViewMatrix)
           << " | D3DXMATRIX read " << (matrixReadable ? "OK" : "FAILED") << "\n";
    output << "EntityList: acknex.dll + " << formatOffset(kOffsetEntityList)
           << " | runtime head " << (entities.headReadable ? formatHex(entities.head) : "unreadable") << "\n";
    output << "EntityNext: entity + " << formatOffset(kOffsetEntityNext) << "\n";
    output << "EntityName: entity + " << formatOffset(kOffsetEntityName) << " (model-name pointer)\n";
    output << "EntityPos: entity + " << formatOffset(kOffsetEntityPosition) << " (Vector3)\n\n";

    if (matrixReadable) {
        output << "ViewMatrix value\n";
        output << "----------------\n";
        output << std::fixed << std::setprecision(6);
        for (const auto& row : matrix.m) {
            output << "[ ";
            for (float value : row) {
                output << std::setw(13) << value << ' ';
            }
            output << "]\n";
        }
        output << '\n';
    }

    output << "Automatic scan results\n";
    output << "----------------------\n";
    output << std::fixed << std::setprecision(1);
    if (detections.localPlayer.has_value()) {
        output << "LocalPlayer: acknex.dll + " << formatOffset(detections.localPlayer->rva)
               << " -> " << formatHex(detections.localPlayer->entityAddress)
               << " | " << detections.localPlayer->entityName
               << " | code references " << detections.localPlayer->codeReferences
               << " | confidence " << std::fixed << std::setprecision(1)
               << detections.localPlayer->score << "%\n";
    } else {
        output << "LocalPlayer: not identified with sufficient confidence\n";
    }

    if (detections.health.has_value()) {
        output << "Character Health: +" << formatOffset(detections.health->offset)
               << " | " << storageName(detections.health->storage)
               << " | confidence " << detections.health->score << "%\n";
    } else {
        output << "Character Health: not identified with sufficient confidence\n";
    }

    if (detections.team.has_value()) {
        output << "Character Team: +" << formatOffset(detections.team->offset)
               << " | " << storageName(detections.team->storage)
               << " | confidence " << detections.team->score << "%\n";
    } else {
        output << "Character Team: not identified with sufficient confidence\n";
    }

    if (detections.alive.has_value()) {
        output << "Character Alive: +" << formatOffset(detections.alive->offset)
               << " | " << storageName(detections.alive->storage)
               << (detections.alive->inverted ? " | inverted/dead flag" : "")
               << " | confidence " << detections.alive->score << "%\n";
    } else {
        output << "Character Alive: not identified with sufficient confidence\n";
    }

    if (detections.bone.has_value()) {
        output << "Character Bone matrix: +" << formatOffset(detections.bone->offset)
               << " | pointer to " << detections.bone->layout
               << " matrices | confidence " << detections.bone->score << "%\n";
    } else {
        output << "Character Bone matrix: not identified with sufficient confidence\n";
    }
    output << '\n';

    output << "LocalPlayer candidates\n";
    output << "----------------------\n";
    if (detections.localPlayerCandidates.empty()) {
        output << "  none\n";
    } else {
        const std::size_t count = std::min<std::size_t>(detections.localPlayerCandidates.size(), 16);
        for (std::size_t index = 0; index < count; ++index) {
            const LocalPlayerCandidate& candidate = detections.localPlayerCandidates[index];
            output << "  " << (index + 1) << ". acknex.dll + " << formatOffset(candidate.rva)
                   << " -> " << formatHex(candidate.entityAddress)
                   << " | " << candidate.entityName
                   << " | section " << candidate.sectionName
                   << " | xrefs " << candidate.codeReferences
                   << " | confidence " << candidate.score << "%"
                   << (candidate.stable ? " | stable" : " | changed")
                   << (candidate.adjacentToEntityArray ? " | pointer-array member" : "")
                   << '\n';
        }
    }
    output << '\n';

    output << "Health candidates\n";
    output << "-----------------\n";
    writeNumericCandidateList(output, detections.healthCandidates);
    output << '\n';

    output << "Team candidates\n";
    output << "---------------\n";
    writeNumericCandidateList(output, detections.teamCandidates);
    output << '\n';

    output << "Alive candidates\n";
    output << "----------------\n";
    writeNumericCandidateList(output, detections.aliveCandidates);
    output << '\n';

    output << "Bone-matrix candidates\n";
    output << "----------------------\n";
    if (detections.boneCandidates.empty()) {
        output << "  none\n";
    } else {
        const std::size_t count = std::min<std::size_t>(detections.boneCandidates.size(), 8);
        for (std::size_t index = 0; index < count; ++index) {
            const BoneCandidate& candidate = detections.boneCandidates[index];
            output << "  " << (index + 1) << ". +" << formatOffset(candidate.offset)
                   << " | " << candidate.layout
                   << " | confidence " << candidate.score << "%\n";
        }
    }
    output << '\n';

    output << "Entity traversal\n";
    output << "----------------\n";
    output << "Entity count: " << entities.entities.size() << "\n";
    output << "Character/FPS count: " << entities.characters.size() << "\n";
    output << "Status: " << entities.stopReason << "\n\n";

    output << "Entities containing CHAR_ or FPS_\n";
    output << "--------------------------------\n";
    if (entities.characters.empty()) {
        output << "none\n";
    } else {
        output << std::fixed << std::setprecision(3);
        for (std::size_t index = 0; index < entities.characters.size(); ++index) {
            const EntityRecord& entity = entities.characters[index];
            output << '[' << std::setw(4) << std::setfill('0') << index << std::setfill(' ') << "] "
                   << "Entity " << formatHex(entity.address)
                   << " | NamePtr " << formatHex(entity.nameAddress)
                   << " | " << entity.name << " | Position ";
            if (entity.positionReadable) {
                output << '(' << entity.position.x << ", " << entity.position.y << ", "
                       << entity.position.z << ')';
            } else {
                output << "<unreadable>";
            }
            output << '\n';
        }
    }

    return output.str();
}

[[nodiscard]] std::filesystem::path executableDirectory() {
    std::vector<wchar_t> buffer(32768);
    const DWORD length = GetModuleFileNameW(
        nullptr, buffer.data(), static_cast<DWORD>(buffer.size()));
    if (length == 0 || length >= buffer.size()) {
        return std::filesystem::current_path();
    }
    return std::filesystem::path(std::wstring(buffer.data(), length)).parent_path();
}

[[nodiscard]] bool writeOutputFile(
    const std::filesystem::path& path,
    const std::string& contents) {
    std::ofstream output(path, std::ios::binary | std::ios::trunc);
    if (!output) {
        return false;
    }

    output.write(contents.data(), static_cast<std::streamsize>(contents.size()));
    output.flush();
    return output.good();
}

void logAutomaticResult(
    const char* label,
    const std::optional<NumericCandidate>& result) {
    if (result.has_value()) {
        std::cout << "[+] " << label << ": +" << formatOffset(result->offset)
                  << " (" << storageName(result->storage) << ", confidence "
                  << std::fixed << std::setprecision(1) << result->score << "%)" << std::endl;
    } else {
        std::cout << "[-] " << label << ": no high-confidence match" << std::endl;
    }
}

} // namespace

int wmain() {
    SetConsoleOutputCP(CP_UTF8);
    std::ios::sync_with_stdio(false);

    try {
        Attachment attachment = waitForAttachment();
        const RemoteMemory memory(attachment.process.get());

        PeInfo pe;
        const std::optional<PeInfo> parsedPe = readPeInfo(memory, attachment.module);
        if (parsedPe.has_value()) {
            pe = *parsedPe;
            std::cout << "[+] PE image parsed: " << pe.sections.size() << " sections, "
                      << static_cast<unsigned>(pe.pointerSize) * 8 << "-bit pointers" << std::endl;
        } else {
            pe.pointerSize = 4;
            std::cout << "[-] PE headers are unreadable; using 32-bit pointer mode and skipping section scans"
                      << std::endl;
        }

        if (pe.pointerSize != 4) {
            std::cout << "[-] Warning: the supplied entity layout is designed for a 32-bit acknex.dll"
                      << std::endl;
        }

        D3DXMATRIX viewMatrix{};
        const bool matrixReadable = memory.read(
            attachment.module.base + kOffsetViewMatrix, viewMatrix);
        std::cout << (matrixReadable ? "[+]" : "[-]")
                  << " ViewMatrix / matViewProj: acknex.dll + "
                  << formatOffset(kOffsetViewMatrix)
                  << (matrixReadable ? " (D3DXMATRIX read OK)" : " (read failed)") << std::endl;

        const EntityScanResult entities = scanEntities(memory, attachment.module, pe.pointerSize);
        if (entities.headReadable) {
            std::cout << "[+] EntityList: acknex.dll + " << formatOffset(kOffsetEntityList)
                      << " -> " << formatHex(entities.head) << std::endl;
        } else {
            std::cout << "[-] EntityList could not be read" << std::endl;
        }

        std::cout << "[+] Traversed " << entities.entities.size() << " entities; found "
                  << entities.characters.size() << " CHAR_/FPS_ entities" << std::endl;
        std::cout << "[i] Entity traversal status: " << entities.stopReason << std::endl;

        std::cout << std::fixed << std::setprecision(3);
        for (const EntityRecord& entity : entities.characters) {
            std::cout << "[ENTITY] " << formatHex(entity.address) << " | " << entity.name
                      << " | Position ";
            if (entity.positionReadable) {
                std::cout << '(' << entity.position.x << ", " << entity.position.y << ", "
                          << entity.position.z << ')';
            } else {
                std::cout << "<unreadable>";
            }
            std::cout << std::endl;
        }

        std::cout << "[i] Running automatic LocalPlayer and Character scans..." << std::endl;
        const AutoDetections detections = runAutomaticScans(
            memory, attachment.module, pe, entities);

        if (detections.localPlayer.has_value()) {
            std::cout << "[+] LocalPlayer: acknex.dll + "
                      << formatOffset(detections.localPlayer->rva) << " -> "
                      << formatHex(detections.localPlayer->entityAddress) << " | "
                      << detections.localPlayer->entityName << " | xrefs "
                      << detections.localPlayer->codeReferences << std::endl;
        } else {
            std::cout << "[-] LocalPlayer: no high-confidence match" << std::endl;
        }

        logAutomaticResult("Character Health", detections.health);
        logAutomaticResult("Character Team", detections.team);
        logAutomaticResult("Character Alive", detections.alive);

        if (detections.bone.has_value()) {
            std::cout << "[+] Character Bone matrix: +"
                      << formatOffset(detections.bone->offset) << " ("
                      << detections.bone->layout << ", confidence "
                      << detections.bone->score << "%)" << std::endl;
        } else {
            std::cout << "[-] Character Bone matrix: no high-confidence match" << std::endl;
        }

        const std::string timestamp = currentLocalTimestamp();
        const std::string header = renderHeader(timestamp, pe, detections);
        const std::string report = renderTextReport(
            timestamp,
            attachment.processId,
            attachment.module,
            pe,
            matrixReadable,
            viewMatrix,
            entities,
            detections);

        const std::filesystem::path directory = executableDirectory();
        const std::filesystem::path headerPath = directory / L"offsets.h";
        const std::filesystem::path reportPath = directory / L"offsets.txt";

        if (!writeOutputFile(headerPath, header)) {
            std::cerr << "[-] Failed to write " << wideToUtf8(headerPath.wstring()) << std::endl;
            return 1;
        }
        if (!writeOutputFile(reportPath, report)) {
            std::cerr << "[-] Failed to write " << wideToUtf8(reportPath.wstring()) << std::endl;
            return 1;
        }

        std::cout << "[+] " << wideToUtf8(headerPath.wstring()) << std::endl;
        std::cout << "[+] " << wideToUtf8(reportPath.wstring()) << std::endl;
        std::cout << "Offsets dumped successfully" << std::endl;
        return 0;
    } catch (const std::exception& exception) {
        std::cerr << "[-] Fatal error: " << exception.what() << std::endl;
        return 1;
    }
}
