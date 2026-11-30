#pragma once

#include <cstddef>
#include <cstdint>
#include <array>
#include <functional>
#include <map>
#include <mutex>
#include <set>
#include <string>
#include <vector>
#include <nlohmann/json.hpp>

struct WyColliderBuildSettings;
struct WyBridgeTask
{
    // onMain is synchronous. The dispatcher checks the scene/lifetime again
    // immediately before executing a queued SDK call on the Max UI thread.
    std::function<nlohmann::json(std::function<nlohmann::json()>)> onMain;
    std::function<void(const wchar_t*)> report;
    std::function<void()> checkpoint;
    std::function<void(std::size_t, std::size_t)> progress;
    std::function<nlohmann::json(std::function<nlohmann::json()>)> writeOnMain;
};

class WyBridgeClient
{
  public:
    WyBridgeClient();
    ~WyBridgeClient();
    WyBridgeClient(const WyBridgeClient&) = delete;
    WyBridgeClient& operator=(const WyBridgeClient&) = delete;
    // Operations run serially on the panel worker. Interrupt alone may be
    // called concurrently, to wake a worker blocked in network I/O.
    // The optional handshake notification runs on the main thread before scene comparison.
    using ConnectionChanged = std::function<void(bool, const std::string&)>;
    nlohmann::json Refresh(const WyBridgeTask& task, bool reconnect = false, const ConnectionChanged& onConnection = {},
                           bool quiet = false);
    nlohmann::json Poll(const WyBridgeTask& task, const std::set<std::string>& dirtyIds, bool rescanAll);
    nlohmann::json AfterOperation(const WyBridgeTask& task);
    bool CanPoll() const;
    void SetVehicle(const nlohmann::json& vehicle, const WyBridgeTask& task);
    void Sync(const std::vector<std::string>& ids, bool toUE, const WyBridgeTask& task, bool firstCreate = false);
    void BuildCollider(const WyColliderBuildSettings& settings, const WyBridgeTask& task);
    void Interrupt();

  private:
    void Connect(const WyBridgeTask& task);
    void Disconnect();
    nlohmann::json Request(const nlohmann::json& request, const WyBridgeTask& task, bool guardLocalSource = false);
    void SyncSelected(const std::vector<std::string>& ids, bool toUE, const WyBridgeTask& task);
    void MergeRemote(const nlohmann::json& reply, std::set<std::string>& dirty);
    void Recompare(nlohmann::json& scene, const std::set<std::string>& ids, const WyBridgeTask& task);
    bool LocalMatches(const std::string& id, const nlohmann::json* item) const;
    nlohmann::json CachedView(const WyBridgeTask& task) const;
    // Only the worker replaces/closes the socket, under this mutex. The UI
    // thread can shut it down without closing or reusing its handle.
    std::mutex socketMutex_;
    std::uintptr_t socket_ = ~std::uintptr_t(0);
    bool winsock_ = false;
    // Keep lightweight outline records and compact UE payloads. The latter let a
    // local-only edit compare against the last UE version without a network read.
    std::map<std::string, std::array<unsigned char, 32>> localVersions_;
    std::map<std::string, std::string> remoteVersions_;
    nlohmann::json vehicle_, hello_;
    nlohmann::json localHeaders_, remoteHeaders_, localNodes_, baseView_;
    std::map<std::string, std::vector<std::uint8_t>> remoteData_;
    std::map<std::string, std::string> statuses_;
    std::set<std::string> afterDirty_;
    std::set<std::string> verifyRemote_;
    bool pendingRescan_ = false;
    bool retryQuietRefresh_ = false;
    std::string cursor_;
    bool compared_ = false;
};
