#include "model-io/model_loader.h"

#include "../common/probe.h"
#include "../common/test_loader.h"
#include "../common/win_handle.h"
#include "../normalize/normalize.h"

#include "../../model-protection/reader.h"
#include <algorithm>
#include <array>
#include <chrono>
#include <cstring>
#include <memory>
#include <string>
#include <thread>
#include <vector>

namespace gs::io
{
namespace
{

using namespace detail;
#include "helper-digest.h"

LoadError file_error(DWORD code)
{
    if (code == ERROR_FILE_NOT_FOUND || code == ERROR_PATH_NOT_FOUND)
        return error(LoadErrorCode::NotFound, LoadStage::Opening);
    if (code == ERROR_ACCESS_DENIED || code == ERROR_SHARING_VIOLATION)
        return error(LoadErrorCode::AccessDenied, LoadStage::Opening);
    return error(LoadErrorCode::IoFailure, LoadStage::Opening);
}

bool local_regular_file(HANDLE file)
{
    if (GetFileType(file) != FILE_TYPE_DISK)
        return false;
    const DWORD length = GetFinalPathNameByHandleW(file, nullptr, 0, VOLUME_NAME_DOS);
    if (!length || length > 32768)
        return false;
    std::wstring path(length + 1, L'\0');
    if (!GetFinalPathNameByHandleW(file, path.data(), length + 1, VOLUME_NAME_DOS))
        return false;
    if (!path.starts_with(L"\\\\?\\") || path.size() < 7 || path[5] != L':')
        return false;
    wchar_t root[]{path[4], L':', L'\\', L'\0'};
    return GetDriveTypeW(root) != DRIVE_REMOTE;
}

std::wstring helper_path()
{
    std::wstring path(32768, L'\0');
    DWORD size = GetModuleFileNameW(nullptr, path.data(), static_cast<DWORD>(path.size()));
    if (!size || size >= path.size())
        return {};
    path.resize(size);
    auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos)
        return {};
    path.resize(slash + 1);
    return path + L"model-io-helper.exe";
}

std::wstring command_line(const std::wstring &path, HANDLE file, HANDLE output, HANDLE status,
                          uint64_t outputBytes, Coordinates coordinates, uint64_t inputBytes)
{
    return L"\"" + path + L"\" " + std::to_wstring(reinterpret_cast<uintptr_t>(file)) + L" " +
           std::to_wstring(reinterpret_cast<uintptr_t>(output)) + L" " +
           std::to_wstring(reinterpret_cast<uintptr_t>(status)) + L" " +
           std::to_wstring(outputBytes) + L" " +
           std::to_wstring(static_cast<uint8_t>(coordinates)) + L" " + std::to_wstring(inputBytes);
}

struct AttributeList
{
    std::vector<uint8_t> buffer;
    LPPROC_THREAD_ATTRIBUTE_LIST list = nullptr;
    ~AttributeList()
    {
        if (list)
            DeleteProcThreadAttributeList(list);
    }
};

LoadResult run_helper(HANDLE file, uint64_t inputBytes, const Probe &probe,
                      const SceneHeader &layout, Coordinates coordinates, std::stop_token stop,
                      const LoaderTestOptions &testOptions, protected_io::Secret *secret)
{
    MEMORYSTATUSEX memory{sizeof(memory)};
    if (!GlobalMemoryStatusEx(&memory))
        return error(LoadErrorCode::IoFailure, LoadStage::Inspecting);
    const uint64_t physicalBudget = memory.ullAvailPhys / 5 * 4 + (memory.ullAvailPhys % 5) * 4 / 5;
    const uint64_t commitBudget =
        memory.ullAvailPageFile / 5 * 4 + (memory.ullAvailPageFile % 5) * 4 / 5;
    const uint64_t availableJobLimit = std::min<uint64_t>(physicalBudget, commitBudget);
    uint64_t temporary = 4ull << 20;
    if (probe.format == SourceFormat::Spz)
    {
        const uint64_t rest = 3ull * ((probe.degree + 1) * (probe.degree + 1) - 1);
        if (!checked_mul(probe.count, 76 + 5 * rest, temporary) ||
            !checked_add(temporary, inputBytes, temporary))
            return error(LoadErrorCode::ResourceLimit, LoadStage::Inspecting,
                         "SPZ peak byte overflow");
    }
    uint64_t estimatedPeak = 0;
    if (!checked_add(layout.totalBytes, temporary, estimatedPeak) ||
        !checked_add(estimatedPeak, (secret ? 76ull : 64ull) << 20, estimatedPeak))
        return error(LoadErrorCode::ResourceLimit, LoadStage::Inspecting, "CPU peak byte overflow");
    if (availableJobLimit < (64ull << 20) || estimatedPeak > physicalBudget ||
        estimatedPeak > commitBudget)
        return error(LoadErrorCode::ResourceLimit, LoadStage::Inspecting,
                     "CPU memory budget: scene=" + std::to_string(layout.totalBytes) +
                         " peak=" + std::to_string(estimatedPeak) +
                         " available_physical=" + std::to_string(memory.ullAvailPhys) +
                         " available_commit=" + std::to_string(memory.ullAvailPageFile));
    const uint64_t jobLimit =
        testOptions.jobMemoryLimitBytes ? testOptions.jobMemoryLimitBytes : availableJobLimit;
    UniqueHandle mapping(CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE,
                                            static_cast<DWORD>(layout.totalBytes >> 32),
                                            static_cast<DWORD>(layout.totalBytes), nullptr));
    if (!mapping.valid())
        return error(LoadErrorCode::OutOfMemory, LoadStage::Inspecting);
    UniqueHandle statusRead, statusWrite, logRead, logWrite;
    HANDLE a, b;
    SECURITY_ATTRIBUTES inherit{sizeof(inherit), nullptr, TRUE};
    if (!SetHandleInformation(file, HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT) ||
        !SetHandleInformation(mapping.get(), HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
        return error(LoadErrorCode::DecoderFailure, LoadStage::Inspecting, "Inheritable handles");
    UniqueHandle nullInput(CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE,
                                       &inherit, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
    if (!nullInput.valid())
        return error(LoadErrorCode::DecoderFailure, LoadStage::Inspecting, "NUL input");
    if (!CreatePipe(&a, &b, &inherit, 0))
        return error(LoadErrorCode::IoFailure, LoadStage::Inspecting);
    statusRead.reset(a);
    statusWrite.reset(b);
    if (!CreatePipe(&a, &b, &inherit, 0))
        return error(LoadErrorCode::IoFailure, LoadStage::Inspecting);
    logRead.reset(a);
    logWrite.reset(b);
    SetHandleInformation(statusRead.get(), HANDLE_FLAG_INHERIT, 0);
    SetHandleInformation(logRead.get(), HANDLE_FLAG_INHERIT, 0);
    UniqueHandle secretWrite;
    if (secret)
    {
        if (!testOptions.helperPath.empty() || !CreatePipe(&a, &b, &inherit, 128))
            return error(LoadErrorCode::AccessDenied, LoadStage::Inspecting);
        nullInput.reset(a);
        secretWrite.reset(b);
        if (!SetHandleInformation(b, HANDLE_FLAG_INHERIT, 0))
            return error(LoadErrorCode::AccessDenied, LoadStage::Inspecting);
    }
    HANDLE handles[]{file, mapping.get(), statusWrite.get(), logWrite.get(), nullInput.get()};
    SIZE_T bytes = 0;
    InitializeProcThreadAttributeList(nullptr, 1, 0, &bytes);
    AttributeList attrs;
    attrs.buffer.resize(bytes);
    attrs.list = reinterpret_cast<LPPROC_THREAD_ATTRIBUTE_LIST>(attrs.buffer.data());
    if (!InitializeProcThreadAttributeList(attrs.list, 1, 0, &bytes) ||
        !UpdateProcThreadAttribute(attrs.list, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST, handles,
                                   sizeof(handles), nullptr, nullptr))
        return error(LoadErrorCode::DecoderFailure, LoadStage::Inspecting, "Handle inheritance");
    STARTUPINFOEXW startup{};
    startup.StartupInfo.cb = sizeof(startup);
    startup.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
    startup.StartupInfo.hStdOutput = logWrite.get();
    startup.StartupInfo.hStdError = logWrite.get();
    startup.StartupInfo.hStdInput = nullInput.get();
    startup.lpAttributeList = attrs.list;
    const auto path =
        testOptions.helperPath.empty() ? helper_path() : testOptions.helperPath.wstring();
    if (path.empty())
        return error(LoadErrorCode::DecoderFailure, LoadStage::Inspecting, "Helper path");
    UniqueHandle pinned;
    if (secret)
        pinned = protected_io::pin_helper(path, helper_digest);
    auto args = command_line(path, file, mapping.get(), statusWrite.get(), layout.totalBytes,
                             coordinates, inputBytes);
    if (secret)
        args += L" protected-v1";
    PROCESS_INFORMATION process{};
    if (!CreateProcessW(path.c_str(), args.data(), nullptr, nullptr, TRUE,
                        CREATE_SUSPENDED | CREATE_NO_WINDOW | EXTENDED_STARTUPINFO_PRESENT, nullptr,
                        nullptr, &startup.StartupInfo, &process))
        return error(LoadErrorCode::DecoderFailure, LoadStage::Inspecting,
                     "CreateProcess " + std::to_string(GetLastError()));
    UniqueHandle child(process.hProcess), thread(process.hThread);
    UniqueHandle job(CreateJobObjectW(nullptr, nullptr));
    UniqueHandle jobEvents(CreateIoCompletionPort(INVALID_HANDLE_VALUE, nullptr, 0, 1));
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION jobInfo{};
    jobInfo.BasicLimitInformation.LimitFlags =
        JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE | JOB_OBJECT_LIMIT_JOB_MEMORY;
    jobInfo.JobMemoryLimit = static_cast<SIZE_T>(jobLimit);
    JOBOBJECT_ASSOCIATE_COMPLETION_PORT association{};
    association.CompletionKey = job.get();
    association.CompletionPort = jobEvents.get();
    if (testOptions.failJobSetup || !job.valid() || !jobEvents.valid() ||
        !SetInformationJobObject(job.get(), JobObjectExtendedLimitInformation, &jobInfo,
                                 sizeof(jobInfo)) ||
        !SetInformationJobObject(job.get(), JobObjectAssociateCompletionPortInformation,
                                 &association, sizeof(association)) ||
        !AssignProcessToJobObject(job.get(), child.get()))
    {
        TerminateProcess(child.get(), 1);
        WaitForSingleObject(child.get(), 3000);
        return error(LoadErrorCode::DecoderFailure, LoadStage::Inspecting, "Job setup");
    }
    if (secret)
    {
        nullInput.reset();
        DWORD written{};
        bool sent = WriteFile(secretWrite.get(), secret->data.data(), 64, &written, nullptr) &&
                    written == 64;
        secret->clear();
        secretWrite.reset();
        if (!sent)
            return error(LoadErrorCode::IoFailure, LoadStage::Decoding);
    }
    statusWrite.reset();
    logWrite.reset();
    std::array<char, 4096> logPrefix{};
    size_t logSize = 0;
    std::jthread drain([&] {
        std::array<char, 4096> block;
        DWORD count;
        while (ReadFile(logRead.get(), block.data(), static_cast<DWORD>(block.size()), &count,
                        nullptr) &&
               count)
        {
            const size_t keep = (std::min)(size_t(count), logPrefix.size() - logSize);
            std::memcpy(logPrefix.data() + logSize, block.data(), keep);
            logSize += keep;
        }
    });
    if (ResumeThread(thread.get()) == DWORD(-1))
    {
        TerminateJobObject(job.get(), 1);
        WaitForSingleObject(child.get(), 3000);
        return error(LoadErrorCode::DecoderFailure, LoadStage::Decoding, "ResumeThread");
    }
    const auto deadline = std::chrono::steady_clock::now() + testOptions.timeout;
    bool cancelled = false, timedOut = false;
    while (WaitForSingleObject(child.get(), 20) == WAIT_TIMEOUT)
    {
        if (stop.stop_requested())
        {
            cancelled = true;
            break;
        }
        if (std::chrono::steady_clock::now() >= deadline)
        {
            timedOut = true;
            break;
        }
    }
    if (cancelled || timedOut)
    {
        TerminateJobObject(job.get(), 1);
        WaitForSingleObject(child.get(), 3000);
        return error(cancelled ? LoadErrorCode::Cancelled : LoadErrorCode::Timeout,
                     LoadStage::Decoding);
    }
    DWORD exitCode = 0, read = 0;
    GetExitCodeProcess(child.get(), &exitCode);
    bool memoryLimitHit = false;
    DWORD event = 0;
    ULONG_PTR key = 0;
    LPOVERLAPPED overlapped = nullptr;
    while (GetQueuedCompletionStatus(jobEvents.get(), &event, &key, &overlapped, 0))
        memoryLimitHit |= key == reinterpret_cast<ULONG_PTR>(job.get()) &&
                          event == JOB_OBJECT_MSG_JOB_MEMORY_LIMIT;
    StatusMessage message{};
    const bool received = ReadFile(statusRead.get(), &message, sizeof(message), &read, nullptr) &&
                          read == sizeof(message) && message.magic == kStatusMagic &&
                          message.version == kProtocolVersion && message.length == sizeof(message);
    JOBOBJECT_LIMIT_VIOLATION_INFORMATION violation{};
    memoryLimitHit |= QueryInformationJobObject(job.get(), JobObjectLimitViolationInformation,
                                                &violation, sizeof(violation), nullptr) &&
                      (violation.ViolationLimitFlags & JOB_OBJECT_LIMIT_JOB_MEMORY);
    if (memoryLimitHit)
        return error(LoadErrorCode::ResourceLimit, LoadStage::Decoding, "Helper memory limit");
    if (!received)
        return error(exitCode == 0 ? LoadErrorCode::DecoderFailure : LoadErrorCode::DecoderCrashed,
                     LoadStage::Decoding, "Helper status missing");
    if (!message.success)
    {
        const auto code = message.code <= static_cast<uint8_t>(LoadErrorCode::ObserverFailure)
                              ? static_cast<LoadErrorCode>(message.code)
                              : LoadErrorCode::DecoderFailure;
        LoadError result =
            error(code, static_cast<LoadStage>(message.stage),
                  std::string(message.diagnostic, strnlen_s(message.diagnostic, 512)));
        if (message.byteOffset != UINT64_MAX)
            result.byteOffset = message.byteOffset;
        return result;
    }
    if (exitCode != 0)
        return error(LoadErrorCode::DecoderCrashed, LoadStage::Decoding);
    if (stop.stop_requested())
        return error(LoadErrorCode::Cancelled, LoadStage::Validating);
    void *view = MapViewOfFile(mapping.get(), secret ? FILE_MAP_WRITE : FILE_MAP_READ, 0, 0, 0);
    if (!view)
        return error(LoadErrorCode::OutOfMemory, LoadStage::Validating);
    if (secret)
    {
        DWORD old{};
        if (!VirtualProtect(view, layout.totalBytes, PAGE_READONLY, &old))
        {
            UnmapViewOfFile(view);
            return error(LoadErrorCode::AccessDenied, LoadStage::Validating);
        }
    }
    UniqueView guard(view);
    auto *header = static_cast<const SceneHeader *>(view);
    if (!validate_scene(*header, layout.totalBytes) || header->count != layout.count ||
        header->shDegree != layout.shDegree || header->sourceFormat != layout.sourceFormat)
        return error(LoadErrorCode::InvalidAttribute, LoadStage::Validating,
                     "Shared scene validation");
    if (stop.stop_requested())
        return error(LoadErrorCode::Cancelled, LoadStage::Validating);
    auto scene = std::make_shared<gs::SplatScene>();
    scene->storage = std::shared_ptr<const void>(
        guard.release(), [sensitive = secret != nullptr, size = layout.totalBytes](const void *p) {
            DWORD old{};
            if (sensitive && VirtualProtect(const_cast<void *>(p), size, PAGE_READWRITE, &old))
                SecureZeroMemory(const_cast<void *>(p), size);
            UnmapViewOfFile(p);
        });
    scene->count = header->count;
    scene->shDegree = header->shDegree;
    scene->sourceFormat = static_cast<gs::SourceFormat>(header->sourceFormat);
    scene->worldOrigin = {header->origin[0], header->origin[1], header->origin[2]};
    scene->bounds = {{header->min[0], header->min[1], header->min[2]},
                     {header->max[0], header->max[1], header->max[2]}};
    scene->maxScale = header->maxScale;
    auto span = [header](ArrayIndex index) {
        const auto *p = reinterpret_cast<const float *>(reinterpret_cast<const uint8_t *>(header) +
                                                        header->offsets[index]);
        return std::span<const float>(p, static_cast<size_t>(header->lengths[index]));
    };
    scene->centerLocal = span(Center);
    scene->scale = span(Scale);
    scene->rotation = span(Rotation);
    scene->opacity = span(Opacity);
    scene->rgb0 = span(Rgb0);
    scene->shRest = span(ShRest);
    return gs::SceneHandle(scene);
}

class ModelLoader final : public IModelLoader
{
  public:
    explicit ModelLoader(LoaderTestOptions options = {}) : options_(std::move(options))
    {
    }

    LoadResult load(const LoadRequest &request, std::stop_token stop,
                    ProgressSink progress) override
    {
        LoadStage stage = LoadStage::Opening;
        struct ObserverException
        {
        };
        try
        {
            auto report = [&](LoadStage next, uint64_t bytes = 0,
                              std::optional<uint64_t> total = {}) {
                stage = next;
                if (progress)
                {
                    try
                    {
                        progress({next, bytes, total});
                    }
                    catch (...)
                    {
                        throw ObserverException{};
                    }
                }
            };
            if (stop.stop_requested())
                return error(LoadErrorCode::Cancelled, stage);
            report(LoadStage::Opening);
            if (request.limits.maxSplats > UINT32_MAX || request.plyCoordinates > Coordinates::Rub)
                return error(LoadErrorCode::ResourceLimit, stage,
                             "Limits may only tighten defaults");
            UniqueHandle file(CreateFileW(request.path.c_str(), GENERIC_READ, FILE_SHARE_READ,
                                          nullptr, OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, nullptr));
            if (!file.valid())
                return file_error(GetLastError());
            if (!local_regular_file(file.get()))
                return error(LoadErrorCode::UnsupportedFormat, stage, "Remote or non-regular file");
            LARGE_INTEGER size{};
            if (!GetFileSizeEx(file.get(), &size))
                return error(LoadErrorCode::IoFailure, stage);
            if (size.QuadPart < 0)
                return error(LoadErrorCode::ResourceLimit, stage, "Input byte limit");
            uint64_t inputBytes = static_cast<uint64_t>(size.QuadPart);
            std::vector<uint8_t> prefix(
                static_cast<size_t>(std::min<uint64_t>(inputBytes, 1 << 20)));
            DWORD read = 0;
            if (!prefix.empty() && (!ReadFile(file.get(), prefix.data(),
                                              static_cast<DWORD>(prefix.size()), &read, nullptr) ||
                                    read != prefix.size()))
                return error(LoadErrorCode::IoFailure, stage);
            report(LoadStage::Inspecting, read, inputBytes);
            std::unique_ptr<protected_io::Secret> secret;
            ProbeResult probe;
            const auto ext = request.path.extension().wstring();
            bool ep = !_wcsicmp(ext.c_str(), L".eply"), es = !_wcsicmp(ext.c_str(), L".espz");
            if (prefix.size() >= 8 && !memcmp(prefix.data(), "GSENC001", 8))
            {
                secret = std::make_unique<protected_io::Secret>();
                protected_io::Reader reader(file.get(), *secret, false, request.path);
                inputBytes = reader.length;
                if (inputBytes > request.limits.maxInputBytes)
                    return error(LoadErrorCode::ResourceLimit, stage);
                probe = probe_file(reader.prefix(), inputBytes, request.limits);
                if ((ep && !reader.ply) || (es && reader.ply) ||
                    (probe.ok && (probe.probe.format == SourceFormat::Ply) != reader.ply))
                    throw protected_io::Invalid{};
            }
            else
            {
                if (ep || es)
                    throw protected_io::Invalid{};
                if (inputBytes > request.limits.maxInputBytes)
                    return error(LoadErrorCode::ResourceLimit, stage);
                probe = probe_file(prefix, inputBytes, request.limits);
            }
            if (!probe.ok)
                return probe.failure;
            auto layout = make_layout(probe.probe, request.limits.maxSceneBytes);
            if (!layout)
                return error(LoadErrorCode::ResourceLimit, stage, "Scene byte limit");
            if (stop.stop_requested())
                return error(LoadErrorCode::Cancelled, stage);
            report(LoadStage::Decoding, 0, inputBytes);
            auto result = run_helper(file.get(), inputBytes, probe.probe, *layout,
                                     request.plyCoordinates, stop, options_, secret.get());
            if (std::holds_alternative<LoadError>(result))
                return result;
            report(LoadStage::Validating, 0, inputBytes);
            if (stop.stop_requested())
                return error(LoadErrorCode::Cancelled, stage);
            report(LoadStage::Ready, inputBytes, inputBytes);
            if (stop.stop_requested())
                return error(LoadErrorCode::Cancelled, stage);
            return result;
        }
        catch (const protected_io::Denied &)
        {
            return error(LoadErrorCode::AccessDenied, stage, "Model authorization required");
        }
        catch (const protected_io::Invalid &)
        {
            return error(LoadErrorCode::InvalidHeader, stage, "Model authentication failed");
        }
        catch (const ObserverException &)
        {
            return error(LoadErrorCode::ObserverFailure, stage);
        }
        catch (const std::bad_alloc &)
        {
            return error(LoadErrorCode::OutOfMemory, stage);
        }
        catch (const std::exception &)
        {
            return error(LoadErrorCode::DecoderFailure, stage);
        }
    }

  private:
    LoaderTestOptions options_;
};

} // namespace

std::unique_ptr<IModelLoader> make_model_loader()
{
    return std::make_unique<ModelLoader>();
}

namespace detail
{
std::unique_ptr<IModelLoader> make_model_loader_for_testing(LoaderTestOptions options)
{
    return std::make_unique<ModelLoader>(std::move(options));
}
} // namespace detail

} // namespace gs::io
